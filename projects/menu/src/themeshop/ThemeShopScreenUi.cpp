#include "ThemeShopScreen.hpp"
#include "BannerClient.hpp"

#include "widgets/ActionButtonStyle.hpp"
#include "settings/SettingsGlassTuning.hpp"

#include "core/DebugLog.hpp"
#include "core/IconPack.hpp"

#include <nxui/core/I18n.hpp>
#include <nxui/core/Renderer.hpp>
#include <nxui/core/ThreadPool.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <filesystem>
#include <functional>
#include <system_error>
#include <vector>
#include <unordered_map>
#include <utility>

namespace {

constexpr int kGridCols = 2;
constexpr int kVisibleRows = 2;
constexpr float kContentInsetX = 24.f;
constexpr float kContentInsetY = 18.f;
constexpr float kHeaderHeight = 78.f;
constexpr float kGridGapX = 16.f;
constexpr float kGridGapY = 20.f;
constexpr float kFooterHintHeight = 74.f;
constexpr float kPreviewAspect = 16.f / 9.f;
constexpr float kSearchButtonWidth = 208.f;
constexpr float kRefreshButtonWidth = 144.f;
constexpr float kHeaderButtonGap = 12.f;
constexpr int kEntriesPerPage = kGridCols * kVisibleRows;
constexpr float kPageButtonWidth = 124.f;
constexpr float kPageCounterWidth = 96.f;
constexpr float kActionButtonRadius = 16.f;
constexpr int kThemeShopBackdropCacheTarget = 2;
constexpr size_t kTextMeasureCacheLimit = 1024;
constexpr size_t kEllipsizeCacheLimit = 1024;

std::unordered_map<std::string, nxui::Vec2> g_textMeasureCache;
std::unordered_map<std::string, std::string> g_ellipsizeCache;

std::string measureCacheKey(nxui::Font* font, const std::string& text) {
    return std::to_string((std::uintptr_t)font) + "\n"
         + std::to_string(font ? font->revision() : 0) + "\n"
         + text;
}

std::string ellipsizeCacheKey(nxui::Font* font, const std::string& text, float maxWidth, float scale) {
    return std::to_string((std::uintptr_t)font)
         + "\n" + std::to_string(font ? font->revision() : 0)
        + "\n" + std::to_string((int)std::lround(maxWidth * 4.f))
        + "\n" + std::to_string((int)std::lround(scale * 1000.f))
        + "\n" + text;
}

nxui::Vec2 measureTextCached(nxui::Font* font, const std::string& text) {
    if (!font || text.empty())
        return font ? font->measure(text) : nxui::Vec2{};

    std::string key = measureCacheKey(font, text);
    auto it = g_textMeasureCache.find(key);
    if (it != g_textMeasureCache.end())
        return it->second;

    nxui::Vec2 size = font->measure(text);
    if (g_textMeasureCache.size() >= kTextMeasureCacheLimit)
        g_textMeasureCache.clear();
    g_textMeasureCache.emplace(std::move(key), size);
    return size;
}

struct GridLayout {
    nxui::Rect header;
    nxui::Rect searchButton;
    nxui::Rect refreshButton;
    nxui::Rect filtersRow;
    nxui::Rect banner;
    nxui::Rect pagePrevButton;
    nxui::Rect pageCounter;
    nxui::Rect pageNextButton;
    nxui::Rect grid;
    float cardW = 0.f;
    float cardH = 0.f;
    bool hasBanner = false;
    bool isMusic = false;
};

struct ThemeShopDesignTokens {
    static constexpr float screenWidth = 1280.0f;
    static constexpr float screenHeight = 720.0f;

    static constexpr float modalRadius = 22.0f;
    static constexpr float sidebarRadius = 24.0f;
    static constexpr float cardRadius = 16.0f;
    static constexpr float previewRadius = 10.0f;
    static constexpr float buttonRadius = 18.0f;

    static constexpr float borderWidth = 1.0f;
    static constexpr float focusedBorderWidth = 2.5f;

    static constexpr float sidebarWidth = 266.0f;

    static constexpr float gridGapX = 14.0f;
    static constexpr float gridGapY = 10.0f;

    static constexpr float cardImageInset = 5.0f;
    static constexpr float cardMetadataInset = 12.0f;
    static constexpr float cardMetadataHeight = 48.0f;

    static constexpr int gridColumns = 2;
    static constexpr int gridRows = 2;
};

nxui::Rect calculateCoverSource(const nxui::Rect& source, const nxui::Rect& destination) {
    if (source.width <= 0.f || source.height <= 0.f || destination.width <= 0.f || destination.height <= 0.f)
        return source;

    const float srcAspect = source.width / source.height;
    const float dstAspect = destination.width / destination.height;
    nxui::Rect crop = source;

    if (srcAspect > dstAspect) {
        const float cropWidth = source.height * dstAspect;
        crop.x += (source.width - cropWidth) * 0.5f;
        crop.width = cropWidth;
    } else {
        const float cropHeight = source.width / dstAspect;
        crop.y += (source.height - cropHeight) * 0.5f;
        crop.height = cropHeight;
    }

    return crop;
}

// hasBanner: the tab uses the banner layout (header, filters and buttons stay
// where they are). bannerVisible: a banner is actually published; false only
// collapses the banner strip, so an empty category never reflows the header.
GridLayout makeGridLayout(const nxui::Rect& content, bool hasBanner = false, bool isMusic = false,
                          bool bannerVisible = true) {
    GridLayout layout;
    layout.hasBanner = hasBanner;
    layout.isMusic = isMusic;

    if (!hasBanner) {
        // Themes tab / Installed tab per redesign.md
        layout.header = {
            content.x + 8.f,
            content.y,
            content.width - 16.f,
            64.f
        };
        layout.searchButton = {
            content.x + 731.f,
            content.y + 20.f,
            151.f,
            44.f
        };
        layout.refreshButton = {
            content.x + 549.f,
            content.y + 20.f,
            164.f,
            44.f
        };
        layout.filtersRow = {
            content.x + 5.f,
            content.y + 73.f,
            364.f,
            40.f
        };
        layout.banner = {0.f, 0.f, 0.f, 0.f};
        layout.grid = {
            content.x,
            content.y + 151.f,
            content.width,
            405.f
        };
        layout.pagePrevButton = {
            content.x + 257.f,
            content.y + 567.f,
            128.f,
            35.f
        };
        layout.pageCounter = {
            content.x + 399.f,
            content.y + 567.f,
            108.f,
            35.f
        };
        layout.pageNextButton = {
            content.x + 521.f,
            content.y + 567.f,
            128.f,
            35.f
        };
        layout.cardW = (layout.grid.width - 14.f) / 2.f; // 434.0f
        layout.cardH = (layout.grid.height - 10.f) / 2.f; // 197.5f
        return layout;
    }

    layout.header = {
        content.x + kContentInsetX,
        content.y + 12.f,
        content.width - kContentInsetX * 2.f,
        58.f
    };

    float searchW = isMusic ? 236.f : 136.f;
    layout.searchButton = {
        layout.header.right() - searchW,
        layout.header.y + (isMusic ? 4.f : 2.f),
        searchW,
        isMusic ? 42.f : 40.f
    };

    float refreshW = isMusic ? 0.f : 140.f;
    layout.refreshButton = {
        layout.searchButton.x - (isMusic ? 0.f : (kHeaderButtonGap + refreshW)),
        layout.header.y + 2.f,
        refreshW,
        40.f
    };

    if (hasBanner) {
        if (!isMusic) {
            // Icons tab: filters row sits above the dynamic banner
            layout.filtersRow = {
                layout.header.x,
                layout.header.bottom() + 4.f,
                layout.header.width,
                32.f
            };
            layout.banner = {
                layout.header.x,
                layout.filtersRow.bottom() + 8.f,
                layout.header.width,
                bannerVisible ? 102.f : 0.f
            };
            const float iconsGridTop = bannerVisible ? layout.banner.bottom() + 10.f
                                                     : layout.filtersRow.bottom() + 10.f;
            layout.grid = {
                content.x + kContentInsetX,
                iconsGridTop,
                content.width - kContentInsetX * 2.f,
                content.bottom() - iconsGridTop - 44.f
            };
        } else {
            // Music tab: banner right below the header, then the filters row
            // (collections on the left, player strip on the right), then the
            // grid, which starts at the filters' bottom edge.
            layout.header = {
                content.x + kContentInsetX,
                content.y + 8.f,
                content.width - kContentInsetX * 2.f,
                58.f
            };
            layout.searchButton = {
                layout.header.right() - searchW,
                layout.header.y + 6.f,
                searchW,
                42.f
            };
            layout.banner = {
                layout.header.x,
                layout.header.bottom() + 4.f,
                layout.header.width,
                bannerVisible ? 96.f : 0.f
            };
            layout.filtersRow = {
                layout.header.x,
                (bannerVisible ? layout.banner.bottom() : layout.header.bottom() - 4.f) + 8.f,
                layout.header.width,
                34.f
            };
            layout.grid = {
                content.x + kContentInsetX,
                layout.filtersRow.bottom() + 8.f,
                content.width - kContentInsetX * 2.f,
                content.bottom() - (layout.filtersRow.bottom() + 8.f) - 44.f
            };
        }
    }

    const float pageControlsW = kPageButtonWidth * 2.f + kPageCounterWidth + kHeaderButtonGap * 2.f;
    const float pageControlsX = layout.grid.x + std::max(0.f, (layout.grid.width - pageControlsW) * 0.5f);
    const float pageControlsY = layout.grid.bottom() + 4.f;
    layout.pagePrevButton = {
        pageControlsX,
        pageControlsY,
        kPageButtonWidth,
        38.f
    };
    layout.pageCounter = {
        layout.pagePrevButton.right() + kHeaderButtonGap,
        pageControlsY,
        kPageCounterWidth,
        38.f
    };
    layout.pageNextButton = {
        layout.pageCounter.right() + kHeaderButtonGap,
        pageControlsY,
        kPageButtonWidth,
        38.f
    };

    layout.cardW = (layout.grid.width - kGridGapX * (kGridCols - 1)) / (float)kGridCols;
    layout.cardH = (layout.grid.height - kGridGapY * (kVisibleRows - 1)) / (float)kVisibleRows;
    return layout;
}

nxui::Rect gridCardRect(const GridLayout& layout, int localIndex) {
    int col = localIndex % kGridCols;
    int row = localIndex / kGridCols;
    float gapX = layout.hasBanner ? kGridGapX : 14.f;
    float gapY = layout.hasBanner ? kGridGapY : 10.f;
    return {
        layout.grid.x + col * (layout.cardW + gapX),
        layout.grid.y + row * (layout.cardH + gapY),
        layout.cardW,
        layout.cardH
    };
}

nxui::Rect detailDialogRect(const nxui::Rect& content) {
    return {
        content.x + 38.f,
        content.y + 42.f,
        content.width - 76.f,
        content.height - 84.f
    };
}

std::vector<nxui::Rect> detailButtonRects(const nxui::Rect& dialog, int count) {
    std::vector<nxui::Rect> rects;
    if (count <= 0)
        return rects;

    float gap = 14.f;
    float width = count == 1 ? 258.f : 246.f;
    float totalWidth = count * width + (count - 1) * gap;
    float x = dialog.right() - 30.f - totalWidth;
    float y = dialog.bottom() - 68.f;
    rects.reserve((size_t)count);
    for (int i = 0; i < count; ++i) {
        rects.push_back({x + i * (width + gap), y, width, 46.f});
    }
    return rects;
}

// Where the card's primary action sits; the draw and the touch code share it.
nxui::Rect musicCardActionRect(const nxui::Rect& card) {
    return {card.right() - 12.f - 132.f, card.bottom() - 12.f - 34.f, 132.f, 34.f};
}

// The player strip sits at the right end of the filters row.
nxui::Rect musicPlayerRect(const GridLayout& layout) {
    const float w = 372.f;
    return {layout.filtersRow.right() - w, layout.filtersRow.y, w, layout.filtersRow.height};
}

nxui::Rect musicTransportRect(const GridLayout& layout, int index) {
    const nxui::Rect strip = musicPlayerRect(layout);
    return {strip.x + 4.f + (float)index * 38.f, strip.y + 1.f, 34.f, strip.height - 2.f};
}
// Header buttons by action code (ThemeShopScreen::HeaderAction order):
// 0 animated, 1 static (the Themes tab's two catalogues, beside the title),
// 2 refresh, 3 search.
nxui::Rect headerActionRect(const GridLayout& layout, int action) {
    if (!layout.hasBanner) {
        switch (action) {
        case 0: return {layout.filtersRow.x, layout.filtersRow.y, 172.f, 40.f};
        case 1: return {layout.filtersRow.x + 179.f, layout.filtersRow.y, 185.f, 40.f};
        case 2: return layout.refreshButton;
        default: return layout.searchButton;
        }
    }
    switch (action) {
    case 0: return {layout.filtersRow.x, layout.filtersRow.y, 140.f, layout.filtersRow.height};
    case 1: return {layout.filtersRow.x + 148.f, layout.filtersRow.y, 130.f, layout.filtersRow.height};
    case 2: return layout.refreshButton;
    case 4: case 5: case 6: case 7: {
        const float w = std::min(158.f, (layout.filtersRow.width - 24.f) / 4.f);
        return {layout.filtersRow.x + (action - 4) * (w + 8.f), layout.filtersRow.y, w, layout.filtersRow.height};
    }
    case 8: case 9: case 10: {
        // Library / Results / Recent: widths follow the labels' room.
        static constexpr float kWidth[3] = {138.f, 138.f, 132.f};
        float x = layout.filtersRow.x;
        for (int i = 0; i < action - 8; ++i)
            x += kWidth[i] + 8.f;
        return {x, layout.filtersRow.y, kWidth[action - 8], layout.filtersRow.height};
    }
    case 11: case 12: case 13: return musicTransportRect(layout, action - 11);
    default: return layout.searchButton;
    }
}

std::vector<nxui::Rect> headerButtonRects(const GridLayout& layout, const std::vector<int>& actions) {
    std::vector<nxui::Rect> rects;
    for (int a : actions)
        rects.push_back(headerActionRect(layout, a));
    return rects;
}

std::string ellipsize(nxui::Font* font, const std::string& text, float maxWidth, float scale) {
    if (!font || text.empty() || maxWidth <= 0.f)
        return text;

    std::string cacheKey = ellipsizeCacheKey(font, text, maxWidth, scale);
    auto cached = g_ellipsizeCache.find(cacheKey);
    if (cached != g_ellipsizeCache.end())
        return cached->second;

    if (measureTextCached(font, text).x * scale <= maxWidth)
        return text;

    std::string out = text;
    while (!out.empty() && measureTextCached(font, out + "...").x * scale > maxWidth) {
        // One whole character at a time: half a Japanese letter draws as a box.
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80)
            out.pop_back();
        if (!out.empty())
            out.pop_back();
    }

    std::string result = out.empty() ? text : out + "...";
    if (g_ellipsizeCache.size() >= kEllipsizeCacheLimit)
        g_ellipsizeCache.clear();
    g_ellipsizeCache.emplace(std::move(cacheKey), result);
    return result;
}

// ---- Music tab helpers ------------------------------------------------------

enum class TransportGlyph { Play, Pause, Next, Previous, Download };

// Drawn with primitives so no font has to carry the symbols.
void drawTransportGlyph(nxui::Renderer& ren, TransportGlyph kind, float cx, float cy, float s,
                        const nxui::Color& c) {
    switch (kind) {
    case TransportGlyph::Play:
        ren.drawTriangle({cx - s * 0.32f, cy - s * 0.5f}, {cx - s * 0.32f, cy + s * 0.5f},
                         {cx + s * 0.55f, cy}, c);
        break;
    case TransportGlyph::Pause:
        ren.drawRoundedRect({cx - s * 0.36f, cy - s * 0.5f, s * 0.26f, s}, c, s * 0.06f);
        ren.drawRoundedRect({cx + s * 0.10f, cy - s * 0.5f, s * 0.26f, s}, c, s * 0.06f);
        break;
    case TransportGlyph::Next:
        ren.drawTriangle({cx - s * 0.50f, cy - s * 0.5f}, {cx - s * 0.50f, cy + s * 0.5f},
                         {cx + s * 0.30f, cy}, c);
        ren.drawRoundedRect({cx + s * 0.34f, cy - s * 0.5f, s * 0.20f, s}, c, s * 0.05f);
        break;
    case TransportGlyph::Previous:
        ren.drawTriangle({cx + s * 0.50f, cy - s * 0.5f}, {cx + s * 0.50f, cy + s * 0.5f},
                         {cx - s * 0.30f, cy}, c);
        ren.drawRoundedRect({cx - s * 0.54f, cy - s * 0.5f, s * 0.20f, s}, c, s * 0.05f);
        break;
    case TransportGlyph::Download:
        ren.drawRoundedRect({cx - s * 0.10f, cy - s * 0.55f, s * 0.20f, s * 0.60f}, c, s * 0.04f);
        ren.drawTriangle({cx - s * 0.42f, cy - s * 0.05f}, {cx + s * 0.42f, cy - s * 0.05f},
                         {cx, cy + s * 0.40f}, c);
        ren.drawRoundedRect({cx - s * 0.46f, cy + s * 0.50f, s * 0.92f, s * 0.12f}, c, s * 0.04f);
        break;
    }
}

// Two quarter notes joined by a beam: the Music tab's header icon.
void drawMusicNoteIcon(nxui::Renderer& ren, const nxui::Rect& r, const nxui::Color& c) {
    const float u = std::min(r.width, r.height);
    const float lx = r.x + u * 0.30f, rx = r.x + u * 0.78f;
    const float headR = u * 0.15f;
    const float top = r.y + u * 0.10f;
    const float lHeadY = r.y + u * 0.78f, rHeadY = r.y + u * 0.66f;
    ren.drawCircle({lx, lHeadY}, headR, c);
    ren.drawCircle({rx, rHeadY}, headR, c);
    ren.drawLine({lx + headR * 0.8f, lHeadY}, {lx + headR * 0.8f, top + u * 0.10f}, c, u * 0.07f);
    ren.drawLine({rx + headR * 0.8f, rHeadY}, {rx + headR * 0.8f, top}, c, u * 0.07f);
    ren.drawLine({lx + headR * 0.8f, top + u * 0.10f}, {rx + headR * 0.8f, top}, c, u * 0.12f);
}

// A title on up to two lines: the first breaks at a space when it can, the
// second is cut with an ellipsis. Cut on whole UTF-8 characters.
std::vector<std::string> wrapTitle(nxui::Font* font, const std::string& text, float maxWidth, float scale) {
    if (!font || text.empty() || maxWidth <= 0.f)
        return {text};
    if (measureTextCached(font, text).x * scale <= maxWidth)
        return {text};

    const std::string key = "wrap2\n" + ellipsizeCacheKey(font, text, maxWidth, scale);
    // Reuse the ellipsis cache: the two lines are stored joined by '\n'.
    auto cached = g_ellipsizeCache.find(key);
    if (cached != g_ellipsizeCache.end()) {
        const std::string& v = cached->second;
        const std::size_t nl = v.find('\n');
        return {v.substr(0, nl), v.substr(nl + 1)};
    }

    // Longest prefix (in whole characters) that fits.
    std::vector<std::size_t> cuts; // byte offsets where a character starts
    for (std::size_t i = 0; i < text.size(); ++i)
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80)
            cuts.push_back(i);
    cuts.push_back(text.size());
    std::size_t lo = 1, hi = cuts.size() - 1, best = 1;
    while (lo <= hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (measureTextCached(font, text.substr(0, cuts[mid])).x * scale <= maxWidth) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    std::size_t cut = cuts[best];
    const std::size_t space = text.rfind(' ', cut);
    if (space != std::string::npos && space > cut / 3)
        cut = space;
    std::string first = text.substr(0, cut);
    std::string rest = text.substr(cut);
    while (!rest.empty() && rest.front() == ' ')
        rest.erase(rest.begin());
    while (!first.empty() && first.back() == ' ')
        first.pop_back();
    rest = ellipsize(font, rest, maxWidth, scale);

    if (g_ellipsizeCache.size() >= kEllipsizeCacheLimit)
        g_ellipsizeCache.clear();
    g_ellipsizeCache.emplace(key, first + "\n" + rest);
    return {first, rest};
}


nxui::Rect fitAspectRect(const nxui::Rect& bounds, float aspect) {
    if (bounds.width <= 0.f || bounds.height <= 0.f || aspect <= 0.f)
        return bounds;

    float width = std::min(bounds.width, bounds.height * aspect);
    float height = width / aspect;
    if (height > bounds.height) {
        height = bounds.height;
        width = height * aspect;
    }

    return {
        bounds.x + (bounds.width - width) * 0.5f,
        bounds.y + (bounds.height - height) * 0.5f,
        width,
        height
    };
}

nxui::Rect detailPreviewRect(const nxui::Rect& dialog) {
    constexpr float kBodyTopInset = 26.f;
    constexpr float kBodyBottomInset = 96.f;
    nxui::Rect bounds = {
        dialog.x + 22.f,
        dialog.y + kBodyTopInset,
        dialog.width * 0.50f,
        dialog.height - kBodyTopInset - kBodyBottomInset
    };
    return fitAspectRect(bounds, kPreviewAspect);
}

struct DetailPreviewControls {
    nxui::Rect prev;
    nxui::Rect counter;
    nxui::Rect next;
};

DetailPreviewControls detailPreviewControls(const nxui::Rect& preview) {
    DetailPreviewControls controls;
    float gap = 10.f;
    float rowY = preview.bottom() + 18.f;
    float rowH = 42.f;
    float prevW = 118.f;
    float counterW = 82.f;
    float nextW = 118.f;
    float totalW = prevW + counterW + nextW + gap * 2.f;
    float startX = preview.x + std::max(0.f, (preview.width - totalW) * 0.5f);

    controls.prev = {startX, rowY, prevW, rowH};
    controls.counter = {controls.prev.right() + gap, rowY, counterW, rowH};
    controls.next = {controls.counter.right() + gap, rowY, nextW, rowH};
    return controls;
}

std::vector<nxui::Rect> detailPreviewControlRects(const DetailPreviewControls& controls,
                                                 const nxui::Rect& preview,
                                                 int screenshotCount) {
    std::vector<nxui::Rect> rects;
    if (screenshotCount <= 0)
        return rects;
    if (screenshotCount > 1)
        rects.push_back(controls.prev);
    rects.push_back(preview);
    if (screenshotCount > 1)
        rects.push_back(controls.next);
    return rects;
}

nxui::Rect lerpRect(const nxui::Rect& from, const nxui::Rect& to, float t) {
    return {
        from.x + (to.x - from.x) * t,
        from.y + (to.y - from.y) * t,
        from.width + (to.width - from.width) * t,
        from.height + (to.height - from.height) * t,
    };
}

nxui::Rect scaledRect(const nxui::Rect& rect, float scale) {
    if (std::abs(scale - 1.f) <= 0.001f) {
        return rect;
    }

    float width = rect.width * scale;
    float height = rect.height * scale;
    return {
        rect.x + (rect.width - width) * 0.5f,
        rect.y + (rect.height - height) * 0.5f,
        width,
        height
    };
}

struct FullscreenOverlayLayout {
    nxui::Rect preview;
    nxui::Rect prev;
    nxui::Rect next;
    nxui::Rect close;
    nxui::Rect counter;
};

FullscreenOverlayLayout makeFullscreenOverlayLayout(const nxui::Rect& content) {
    FullscreenOverlayLayout layout;
    nxui::Rect inner = content.shrunk(18.f);
    nxui::Rect previewBounds = {
        inner.x + 44.f,
        inner.y + 44.f,
        inner.width - 88.f,
        inner.height - 88.f
    };
    layout.preview = fitAspectRect(previewBounds, kPreviewAspect);
    layout.prev = {inner.x + 16.f, layout.preview.y + layout.preview.height * 0.5f - 24.f, 92.f, 48.f};
    layout.next = {inner.right() - 108.f, layout.preview.y + layout.preview.height * 0.5f - 24.f, 92.f, 48.f};
    layout.close = {inner.right() - 128.f, inner.y + 18.f, 112.f, 40.f};
    layout.counter = {inner.x + (inner.width - 84.f) * 0.5f, inner.y + 18.f, 84.f, 40.f};
    return layout;
}

nxui::Rect fitTextureRect(const nxui::Rect& bounds, const nxui::Texture* texture) {
    if (!texture || texture->width() <= 0 || texture->height() <= 0)
        return bounds;

    float texW = (float)texture->width();
    float texH = (float)texture->height();
    float scale = std::min(bounds.width / texW, bounds.height / texH);
    float width = texW * scale;
    float height = texH * scale;
    return {
        bounds.x + (bounds.width - width) * 0.5f,
        bounds.y + (bounds.height - height) * 0.5f,
        width,
        height
    };
}

void drawSpinner(nxui::Renderer& ren, const nxui::Vec2& center, float radius,
                 float time, const nxui::Color& color, float opacity) {
    constexpr int kSegments = 12;
    for (int i = 0; i < kSegments; ++i) {
        float angle = ((float)i / (float)kSegments) * 6.2831853f + time * 5.0f;
        float lead = std::fmod((float)i + time * 12.f, (float)kSegments) / (float)kSegments;
        float alpha = std::clamp(0.12f + lead * 0.88f, 0.f, 1.f) * opacity;
        nxui::Vec2 from = {center.x + std::cos(angle) * (radius - 7.f), center.y + std::sin(angle) * (radius - 7.f)};
        nxui::Vec2 to = {center.x + std::cos(angle) * radius, center.y + std::sin(angle) * radius};
        ren.drawLine(from, to, color.withAlpha(alpha), 3.f);
    }
}

void drawChip(nxui::Renderer& ren, nxui::Font* font, const nxui::Rect& rect,
              const std::string& text, const nxui::Color& fill, const nxui::Color& border,
              const nxui::Color& textColor, float opacity, float scale = 0.72f) {
    float borderWidth = rect.height >= 42.f ? 1.8f : (rect.height >= 34.f ? 1.5f : 1.3f);
    ren.drawRoundedRect(rect, fill.withAlpha(fill.a * opacity), rect.height * 0.5f);
    ren.drawRoundedRectOutline(rect, border.withAlpha(border.a * opacity), rect.height * 0.5f, borderWidth);
    if (font) {
        std::string fitted = ellipsize(font, text, rect.width - 16.f, scale);
        nxui::Vec2 size = measureTextCached(font, fitted);
        ren.drawText(fitted,
                     {rect.x + (rect.width - size.x * scale) * 0.5f,
                      rect.y + (rect.height - size.y * scale) * 0.5f},
                     font,
                     textColor.withAlpha(opacity),
                     scale);
    }
}

void drawActionButtonChip(nxui::Renderer& ren,
                          nxui::Font* font,
                          const nxui::Rect& rect,
                          const std::string& text,
                          const nxui::Theme* theme,
                          const nxui::Color& textColor,
                          float opacity,
                          float emphasis,
                          float accentMix = -1.f,
                          float scale = 0.72f) {
    auto style = switchu::ui::resolveActionButtonStyle(theme, opacity, emphasis, accentMix);
    nxui::Rect buttonRect = switchu::ui::scaledActionButtonRect(rect, style.scale);
    float radius = std::min(kActionButtonRadius, buttonRect.height * 0.5f);

    switchu::ui::drawActionButtonChrome(ren, rect, radius, style);

    if (font) {
        float textScale = scale * style.scale;
        std::string fitted = ellipsize(font, text, buttonRect.width - 24.f, textScale);
        nxui::Vec2 size = measureTextCached(font, fitted);
        ren.drawText(fitted,
                     {buttonRect.x + (buttonRect.width - size.x * textScale) * 0.5f,
                      buttonRect.y + (buttonRect.height - size.y * textScale) * 0.5f},
                     font,
                     textColor.withAlpha(textColor.a * opacity),
                     textScale);
    }
}

void drawLiquidGlassPanel(nxui::Renderer& ren,
                          const nxui::Theme* theme,
                          const nxui::Rect& rect,
                          float radius,
                          float opacity,
                          float borderBoost = 1.f) {
    if (!theme || opacity <= 0.01f)
        return;

    const auto& tuning = settings::debug::settingsGlassTuning();
    nxui::LiquidGlassSettings savedGlass = ren.liquidGlassSettings();
    auto& glass = ren.liquidGlassSettings();
    glass.refractionIntensity = std::clamp(tuning.refractionIntensity, 0.0f, 1.5f);
    glass.blurIntensity = std::max(0.0f, tuning.shaderBlurIntensity);
    glass.noiseIntensity = 0.0f;
    glass.glowIntensity = std::max(0.0f, tuning.glowIntensity);
    glass.saturation = std::max(0.0f, tuning.saturation);
    glass.opacityMultiplier = 1.0f;
    glass.roughness = std::max(0.0f, tuning.roughness);
    glass.powerFactor = std::max(1.001f, tuning.powerFactor);

    nxui::Rect glassRect = rect.shrunk(std::max(0.0f, tuning.inset));
    float glassRadius = std::max(12.0f, radius - std::max(0.0f, tuning.inset) * 0.5f);
    nxui::Color glassTint = theme->panelBase.withAlpha(theme->mode == nxui::ThemeMode::Dark
        ? std::clamp(tuning.tintAlphaDark, 0.0f, 1.0f)
        : std::clamp(tuning.tintAlphaLight, 0.0f, 1.0f));

    ren.drawLiquidGlass(kThemeShopBackdropCacheTarget,
                        glassRect,
                        glassRadius,
                        glassTint,
                        opacity,
                        std::clamp(tuning.shade, 0.0f, 1.0f));
    ren.drawRoundedRectOutline(glassRect,
                               theme->panelBorder.withAlpha(0.24f * borderBoost * opacity),
                               glassRadius,
                               1.2f);
    ren.drawRoundedRectOutline(glassRect.shrunk(1.5f),
                               theme->panelHighlight.withAlpha(0.08f * opacity),
                               std::max(0.f, glassRadius - 1.5f),
                               1.0f);
    ren.liquidGlassSettings() = savedGlass;
}

void drawPreviewPlaceholder(nxui::Renderer& ren,
                            nxui::Font* smallFont,
                            const nxui::Theme* theme,
                            const nxui::Rect& rect,
                            const std::string& label,
                            bool loading,
                            float time,
                            float opacity) {
    ren.drawRoundedRect(rect, theme->panelBase.withAlpha(0.16f * opacity), 14.f);
    ren.drawRoundedRectOutline(rect, theme->panelBorder.withAlpha(0.18f * opacity), 14.f, 1.f);

    nxui::Rect inner = {rect.x + 4.f, rect.y + 4.f, rect.width - 8.f, rect.height - 8.f};
    ren.drawRoundedRect(inner, theme->background.withAlpha(0.22f * opacity), 12.f);

    nxui::Vec2 center = {inner.x + inner.width * 0.5f, inner.y + inner.height * 0.5f};
    if (loading) {
        drawSpinner(ren, {center.x, center.y - 12.f}, 14.f, time, theme->cursorNormal, opacity);
    }

    if (smallFont && !label.empty()) {
        std::string fitted = ellipsize(smallFont, label, inner.width - 20.f, 0.64f);
        nxui::Vec2 size = measureTextCached(smallFont, fitted);
        float textY = center.y + (loading ? 12.f : -size.y * 0.32f);
        ren.drawText(fitted,
                     {inner.x + (inner.width - size.x * 0.64f) * 0.5f, textY},
                     smallFont,
                     theme->textSecondary.withAlpha(0.92f * opacity),
                     0.64f);
    }
}

void drawBuiltInThemePreview(nxui::Renderer& ren,
                             nxui::Font* smallFont,
                             const nxui::Rect& rect,
                             bool light,
                             float opacity) {
    // The original built-in themes have no wallpaper or screenshot asset.
    // Keep their preview honest and zero-byte: a miniature of the launcher's own
    // chrome, painted from the dark/light palette rather than a fake photo.
    const nxui::Color background = light ? nxui::Color(0.79f, 0.85f, 0.91f, opacity)
                                        : nxui::Color(0.035f, 0.055f, 0.080f, opacity);
    const nxui::Color panel = light ? nxui::Color(0.94f, 0.97f, 1.00f, 0.72f * opacity)
                                    : nxui::Color(0.14f, 0.19f, 0.25f, 0.78f * opacity);
    const nxui::Color accent = light ? nxui::Color(0.13f, 0.46f, 0.89f, opacity)
                                     : nxui::Color(0.18f, 0.58f, 1.00f, opacity);
    const nxui::Color muted = light ? nxui::Color(0.32f, 0.42f, 0.53f, 0.78f * opacity)
                                    : nxui::Color(0.74f, 0.82f, 0.91f, 0.70f * opacity);

    ren.drawRoundedRect(rect, background, 14.f);
    ren.drawRoundedRectOutline(rect, accent.withAlpha(0.45f * opacity), 14.f, 1.f);
    const nxui::Rect inner = rect.shrunk(7.f);
    const nxui::Rect topBar = {inner.x, inner.y, inner.width, std::max(14.f, inner.height * 0.17f)};
    ren.drawRoundedRect(topBar, panel, 8.f);
    ren.drawRoundedRect({topBar.x + 8.f, topBar.y + topBar.height * 0.38f, topBar.width * 0.32f, 2.f}, accent, 1.f);
    const nxui::Rect sidebar = {inner.x, topBar.bottom() + 5.f, std::max(17.f, inner.width * 0.14f),
                                inner.bottom() - topBar.bottom() - 5.f};
    ren.drawRoundedRect(sidebar, panel, 8.f);
    const float iconSize = std::max(5.f, sidebar.width * 0.38f);
    for (int index = 0; index < 3; ++index) {
        const nxui::Rect icon = {sidebar.x + (sidebar.width - iconSize) * 0.5f,
                                 sidebar.y + 9.f + index * (iconSize + 7.f), iconSize, iconSize};
        ren.drawRoundedRect(icon, index == 0 ? accent : muted.withAlpha(0.48f * opacity), iconSize * 0.35f);
    }
    const nxui::Rect content = {sidebar.right() + 6.f, topBar.bottom() + 5.f,
                                inner.right() - sidebar.right() - 6.f, inner.bottom() - topBar.bottom() - 5.f};
    const nxui::Rect hero = {content.x, content.y, content.width, content.height * 0.58f};
    ren.drawRoundedRect(hero, panel, 9.f);
    ren.drawRoundedRect({hero.x + hero.width * 0.10f, hero.y + hero.height * 0.23f,
                         hero.width * 0.64f, 3.f}, muted, 1.f);
    ren.drawRoundedRect({hero.x + hero.width * 0.10f, hero.y + hero.height * 0.43f,
                         hero.width * 0.43f, 2.f}, muted.withAlpha(0.70f * opacity), 1.f);
    const float cardGap = 4.f;
    const float cardWidth = (content.width - cardGap * 2.f) / 3.f;
    for (int index = 0; index < 3; ++index) {
        const nxui::Rect card = {content.x + index * (cardWidth + cardGap), hero.bottom() + 5.f,
                                 cardWidth, std::max(8.f, content.bottom() - hero.bottom() - 5.f)};
        ren.drawRoundedRect(card, index == 0 ? accent.withAlpha(0.72f * opacity) : panel, 5.f);
    }
    if (smallFont) {
        // Right-aligned by measuring: the product name is longer than the old
        // fixed 46 px slot allowed for.
        const std::string brand = "OmniLaunch";
        const float brandW = measureTextCached(smallFont, brand).x * 0.42f;
        ren.drawText(brand, {inner.right() - brandW - 8.f, topBar.y + 4.f}, smallFont,
                     light ? nxui::Color(0.08f, 0.18f, 0.29f, opacity) : nxui::Color::white().withAlpha(opacity),
                     0.42f);
    }
}

void drawThemePreview(nxui::Renderer& ren,
                      nxui::Font* smallFont,
                      const nxui::Theme* theme,
                      const nxui::Rect& rect,
                      const nxui::Texture* texture,
                      const std::string& placeholderLabel,
                      bool loading,
                      float time,
                      float opacity,
                      int sheetCols = 0,
                      int sheetRows = 0,
                      float sheetFps = 10.f,
                      bool builtInDefault = false,
                      bool builtInLight = false) {
    if (!theme)
        return;

    if (texture && texture->valid()) {
        ren.drawRoundedRect(rect, theme->panelBase.withAlpha(0.14f * opacity), 14.f);
        ren.drawRoundedRectOutline(rect, theme->panelBorder.withAlpha(0.18f * opacity), 14.f, 1.f);
        nxui::Rect inner = {rect.x + 4.f, rect.y + 4.f, rect.width - 8.f, rect.height - 8.f};
        ren.drawRoundedRect(inner, nxui::Color(0.f, 0.f, 0.f, 0.14f * opacity), 12.f);
        if (sheetCols > 0 && sheetRows > 0) {
            // A folha traz os quadros em grade; o cartao percorre um por vez.
            // Anima sem baixar nada alem da propria imagem, e sem guardar um
            // laco inteiro de texturas para uma miniatura.
            const int total = sheetCols * sheetRows;
            const int frame = ((int)(time * sheetFps)) % total;
            const float cw = (float)texture->width() / (float)sheetCols;
            const float ch = (float)texture->height() / (float)sheetRows;
            const nxui::Rect src{(frame % sheetCols) * cw, (frame / sheetCols) * ch, cw, ch};
            // O destino usa a proporcao de uma celula, nao da folha inteira.
            const float cellAspect = cw / ch;
            float dw = inner.width, dh = inner.width / cellAspect;
            if (dh > inner.height) { dh = inner.height; dw = inner.height * cellAspect; }
            const nxui::Rect dest{inner.x + (inner.width - dw) * 0.5f,
                                  inner.y + (inner.height - dh) * 0.5f, dw, dh};
            ren.drawTextureRoundedSub(texture, src, dest, 12.f,
                                      nxui::Color(1.f, 1.f, 1.f, opacity));
            return;
        }
        ren.drawTextureRounded(texture,
                               fitTextureRect(inner, texture),
                               12.f,
                               nxui::Color(1.f, 1.f, 1.f, opacity));
        return;
    }

    if (builtInDefault) {
        drawBuiltInThemePreview(ren, smallFont, rect, builtInLight, opacity);
        return;
    }

    drawPreviewPlaceholder(ren, smallFont, theme, rect, placeholderLabel, loading, time, opacity);
}

void drawDynamicBanner(nxui::Renderer& ren,
                       nxui::Font* font,
                       nxui::Font* smallFont,
                       const nxui::Theme* theme,
                       const nxui::Rect& rect,
                       const BannerClient::BannerItem& banner,
                       const nxui::Texture* bannerTex,
                       float time,
                       float opacity,
                       int currentDot,
                       int totalDots) {
    (void)theme;
    (void)time;
    auto parseHex = [](const std::string& hex, const nxui::Color& def) -> nxui::Color {
        if (hex.size() >= 7 && hex[0] == '#') {
            try {
                float r = std::stoi(hex.substr(1, 2), nullptr, 16) / 255.f;
                float g = std::stoi(hex.substr(3, 2), nullptr, 16) / 255.f;
                float b = std::stoi(hex.substr(5, 2), nullptr, 16) / 255.f;
                return nxui::Color(r, g, b, 1.f);
            } catch (...) {}
        }
        return def;
    };

    nxui::Color bgStart = parseHex(banner.bgStart, nxui::Color(0.0f, 0.11f, 0.29f, 1.f));
    nxui::Color bgEnd = parseHex(banner.bgEnd, nxui::Color(0.0f, 0.22f, 0.51f, 1.f));

    // A finished composition: show the picture alone, cover-cropped from its
    // centre so the baked-in carousel dots at the bottom edge fall outside.
    // While it loads (or if it fails) the metadata drawing below is used, so a
    // title is always readable.
    if (banner.textInImage && bannerTex && bannerTex->valid() && bannerTex->width() > 0 && bannerTex->height() > 0) {
        ren.drawRoundedRect(rect, bgStart.withAlpha(opacity), 20.f);
        const nxui::Rect full{0.f, 0.f, (float)bannerTex->width(), (float)bannerTex->height()};
        ren.drawTextureRoundedSub(bannerTex, calculateCoverSource(full, rect), rect, 20.f,
                                  nxui::Color::white().withAlpha(opacity));
        const bool youtube = (banner.badge == "youtube");
        const nxui::Color edge = youtube ? nxui::Color(0.40f, 0.15f, 0.85f, 0.85f * opacity)
                                         : nxui::Color(0.0f, 0.65f, 1.0f, 0.85f * opacity);
        ren.drawRoundedRectOutline(rect, edge, 20.f, 2.0f);
        if (totalDots > 1) {
            const float dotW = 6.f, gap = 6.f, active = 22.f;
            const float total = active + (float)(totalDots - 1) * (dotW + gap);
            float x = rect.x + (rect.width - total) * 0.5f;
            for (int i = 0; i < totalDots; ++i) {
                const float w = (i == currentDot) ? active : dotW;
                ren.drawRoundedRect({x, rect.bottom() - 12.f, w, 5.f},
                                    (i == currentDot ? nxui::Color(0.0f, 0.70f, 1.0f, 0.95f * opacity)
                                                     : nxui::Color::white().withAlpha(0.35f * opacity)), 2.5f);
                x += w + gap;
            }
        }
        return;
    }

    // Base background
    ren.drawRoundedRect(rect, bgStart.withAlpha(0.92f * opacity), 20.f);

    // Neon glow outline
    const bool isYt = (banner.badge == "youtube");
    nxui::Color glow = isYt ? nxui::Color(0.40f, 0.15f, 0.85f, 0.85f * opacity)
                            : nxui::Color(0.0f, 0.65f, 1.0f, 0.85f * opacity);
    ren.drawRoundedRectOutline(rect, glow, 20.f, 2.0f);
    ren.drawRoundedRectOutline(rect.expanded(1.5f), glow.withAlpha(0.35f * opacity), 21.5f, 1.5f);

    // Artwork on right
    float artW = banner.title.empty() ? rect.width : rect.width * 0.40f;
    nxui::Rect artRect = {rect.right() - artW, rect.y, artW, rect.height};
    if (bannerTex && bannerTex->valid()) {
        float tw = (float)bannerTex->width();
        float th = (float)bannerTex->height();
        if (tw > 0.f && th > 0.f) {
            float destAspect = artRect.width / artRect.height;
            float srcAspect = tw / th;
            nxui::Rect srcRect;
            if (srcAspect > destAspect) {
                float cropW = th * destAspect;
                srcRect = {tw - cropW, 0.f, cropW, th};
            } else {
                float cropH = tw / destAspect;
                srcRect = {0.f, (th - cropH) * 0.5f, tw, cropH};
            }
            ren.pushClipRect(rect);
            ren.drawTextureRoundedSub(bannerTex, srcRect, artRect, 20.f, nxui::Color::white().withAlpha(opacity));
            ren.popClipRect();
        }
    }

    if (banner.title.empty())
        return;

    // Badge on left
    nxui::Rect badgeRect = {rect.x + 24.f, rect.y + (rect.height - 52.f) * 0.5f, 52.f, 52.f};
    if (isYt) {
        nxui::Rect ytRect = {badgeRect.x, rect.y + (rect.height - 40.f) * 0.5f, 58.f, 40.f};
        ren.drawRoundedRect(ytRect, nxui::Color(0.95f, 0.10f, 0.10f, opacity), 12.f);
        ren.drawTriangle({ytRect.x + 23.f, ytRect.y + 11.f},
                         {ytRect.x + 23.f, ytRect.bottom() - 11.f},
                         {ytRect.right() - 18.f, ytRect.y + ytRect.height * 0.5f},
                         nxui::Color::white().withAlpha(opacity));
    } else {
        ren.drawCircle({badgeRect.x + 26.f, badgeRect.y + 26.f}, 26.f, nxui::Color(0.0f, 0.40f, 0.85f, 0.35f * opacity));
        ren.drawCircle({badgeRect.x + 26.f, badgeRect.y + 26.f}, 26.f, nxui::Color(0.0f, 0.65f, 1.0f, 0.85f * opacity));
        if (font) {
            ren.drawText("★", {badgeRect.x + 14.f, badgeRect.y + 12.f}, font, nxui::Color(0.0f, 0.75f, 1.0f, opacity), 1.15f);
        }
    }

    // Text
    float textX = badgeRect.right() + 18.f;
    float maxTextW = std::max(160.f, artRect.x - textX - 16.f);
    if (font && !banner.title.empty()) {
        float titleScale = 0.98f;
        nxui::Vec2 titleSize = measureTextCached(font, banner.title);
        if (titleSize.x * titleScale > maxTextW && maxTextW > 100.f) {
            titleScale = std::max(0.70f, maxTextW / titleSize.x);
        }
        std::string titleFitted = ellipsize(font, banner.title, maxTextW, titleScale);
        ren.drawText(titleFitted, {textX + 1.f, rect.y + 26.f + 1.f}, font, nxui::Color::black().withAlpha(0.60f * opacity), titleScale);
        ren.drawText(titleFitted, {textX, rect.y + 26.f}, font, nxui::Color::white().withAlpha(opacity), titleScale);
    }
    if (smallFont && !banner.subtitle.empty()) {
        float subScale = 0.76f;
        nxui::Vec2 subSize = measureTextCached(smallFont, banner.subtitle);
        if (subSize.x * subScale > maxTextW && maxTextW > 100.f) {
            subScale = std::max(0.58f, maxTextW / subSize.x);
        }
        std::string subFitted = ellipsize(smallFont, banner.subtitle, maxTextW, subScale);
        ren.drawText(subFitted, {textX, rect.y + 58.f}, smallFont, nxui::Color(0.82f, 0.88f, 1.0f, 0.90f * opacity), subScale);
    }

    // Dots indicator at bottom center: only when there is something to page through.
    if (totalDots <= 1)
        return;
    int nDots = std::max(1, totalDots);
    float dotGap = 6.f;
    float activeDotW = 22.f, inactDotW = 6.f, dotH = 6.f;
    float totalW = activeDotW + (nDots - 1) * inactDotW + (nDots - 1) * dotGap;
    float curX = rect.x + (rect.width - totalW) * 0.5f;
    float dotY = rect.bottom() - 14.f;
    for (int i = 0; i < nDots; ++i) {
        bool active = (i == currentDot);
        float w = active ? activeDotW : inactDotW;
        nxui::Rect dotRect = {curX, dotY, w, dotH};
        if (active) {
            ren.drawRoundedRect(dotRect, nxui::Color(0.0f, 0.70f, 1.0f, 0.95f * opacity), 3.f);
        } else {
            ren.drawRoundedRect(dotRect, nxui::Color::white().withAlpha(0.30f * opacity), 3.f);
        }
        curX += w + dotGap;
    }
}



std::string transferLabel(const ThemeTransferState& state) {
    if (state.label().empty())
        return {};
    if (state.progress01() < 0.f || state.progress01() > 1.f)
        return state.label();

    int percent = (int)std::lround(state.progress01() * 100.f);
    return state.label() + " (" + std::to_string(percent) + "%)";
}

// Sizes a player can act on, not exact byte counts.
//
// The decimal is dropped above 100 of a unit: "1,2 GB" tells you whether the
// theme fits, "847,3 MB" only makes the line longer. The unit is binary, which
// is what the console's own storage screen counts in, so the two agree.
std::string formatBytes(std::uint64_t bytes) {
    if (bytes == 0)
        return {};
    const char* units[] = {"KB", "MB", "GB"};
    double value = (double)bytes / 1024.0;
    int unit = 0;
    while (value >= 1024.0 && unit < 2) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), value >= 100.0 ? "%.0f %s" : "%.1f %s", value, units[unit]);
    return buffer;
}

} // namespace

// Both catalogue tabs render the same way and read the same list; what tells
// them apart is which entries survive the filter below.
bool ThemeShopScreen::isCommunityTab() const {
    return m_tabIndex == 1 || m_tabIndex == 2;
}

bool ThemeShopScreen::isThemesTab() const {
    return m_tabIndex == 1;
}

bool ThemeShopScreen::isAnimatedTab() const {
    return m_tabIndex == 1 && m_themeCatalogAnimated;
}

bool ThemeShopScreen::isIconTab() const {
    return m_tabIndex == 2;
}

std::vector<ThemeShopScreen::HeaderAction> ThemeShopScreen::headerActions() const {
    if (isThemesTab())
        return {HeaderAction::ShowAnimated, HeaderAction::ShowStatic, HeaderAction::Refresh, HeaderAction::Search};
    if (m_tabIndex == 0)
        return {HeaderAction::ShowAnimated, HeaderAction::ShowStatic, HeaderAction::Search};
    if (isIconTab())
        return {HeaderAction::IconPopular, HeaderAction::IconRecent, HeaderAction::IconNew,
                HeaderAction::IconAll, HeaderAction::Refresh, HeaderAction::Search};
    if (isMusicTab())
        return m_musicHeaders;
    return {HeaderAction::Search};
}

ThemeShopScreen::HeaderAction ThemeShopScreen::headerActionForCollection(YouTubeClient::Collection c) {
    switch (c) {
    case YouTubeClient::Collection::Results: return HeaderAction::MusicResults;
    case YouTubeClient::Collection::Recent: return HeaderAction::MusicRecent;
    case YouTubeClient::Collection::Library:
    default: return HeaderAction::MusicLibrary;
    }
}

int ThemeShopScreen::musicHeaderIndexOf(HeaderAction action) const {
    for (int i = 0; i < (int)m_musicHeaders.size(); ++i)
        if (m_musicHeaders[(size_t)i] == action)
            return i;
    return -1;
}

// The header button focus lands on when entering the header from the grid.
int ThemeShopScreen::defaultHeaderIndex() const {
    if (isMusicTab()) {
        const int i = musicHeaderIndexOf(headerActionForCollection(m_youTubeClient.collection()));
        return i >= 0 ? i : 0;
    }
    return 0;
}

ThemeShopScreen::HeaderAction ThemeShopScreen::headerActionAt(int index) const {
    const auto actions = headerActions();
    if (actions.empty())
        return HeaderAction::Search;
    return actions[(size_t)std::clamp(index, 0, (int)actions.size() - 1)];
}

bool ThemeShopScreen::isHeaderActionAvailable(HeaderAction action) const {
    if (!isIconTab())
        return true;
    switch (action) {
    case HeaderAction::IconPopular:
        return std::any_of(m_allIconEntries.begin(), m_allIconEntries.end(),
            [](const auto& e) { return !e.builtin && e.downloads7d.has_value(); });
    case HeaderAction::IconRecent:
        return std::any_of(m_allIconEntries.begin(), m_allIconEntries.end(),
            [](const auto& e) { return !e.builtin && e.updatedAt.has_value(); });
    case HeaderAction::IconNew:
        return std::any_of(m_allIconEntries.begin(), m_allIconEntries.end(),
            [](const auto& e) { return !e.builtin && e.publishedAt.has_value(); });
    case HeaderAction::IconAll:
    case HeaderAction::Refresh:
    case HeaderAction::Search:
    default:
        return true;
    }
}

void ThemeShopScreen::setMusicCollection(YouTubeClient::Collection c) {
    if (m_youTubeClient.collection() == c)
        return;
    // Selection (a track id) and page are stored per collection, so each one
    // comes back exactly as it was left.
    m_youTubeClient.setCollection(c);
    closeDetail();
    m_musicDeleteArmedId.clear();
    ensureSelectionVisible();
}

void ThemeShopScreen::runHeaderAction(HeaderAction action) {
    switch (action) {
    case HeaderAction::ShowAnimated:
    case HeaderAction::ShowStatic:
        if (m_tabIndex == 0) {
            const bool animated = action == HeaderAction::ShowAnimated;
            if (m_installedThemeAnimated != animated) {
                const int oldCategory = m_installedThemeAnimated ? 1 : 0;
                m_installedCategorySelectedId[oldCategory] = m_themeShopSelectedId;
                m_installedCategoryScrollRow[oldCategory] = m_installedScrollRow;
                m_installedThemeAnimated = animated;
                const int newCategory = animated ? 1 : 0;
                m_themeShopSelectedId = m_installedCategorySelectedId[newCategory];
                m_installedScrollRow = m_installedCategoryScrollRow[newCategory];
                closeDetail();
                applySearchFilter();
                ensureSelectionVisible();
            }
        } else {
            setThemeCatalogAnimated(action == HeaderAction::ShowAnimated);
        }
        break;
    case HeaderAction::Refresh:
        if (isIconTab()) {
            refreshIconCatalog();
            BannerClient::instance().refresh(true); // the Icons refresh also updates its banners
        } else {
            refreshCommunityCatalog();
        }
        break;
    case HeaderAction::Search: promptSearchQuery(); break;
    case HeaderAction::MusicLibrary: setMusicCollection(YouTubeClient::Collection::Library); break;
    case HeaderAction::MusicResults: setMusicCollection(YouTubeClient::Collection::Results); break;
    case HeaderAction::MusicRecent: setMusicCollection(YouTubeClient::Collection::Recent); break;
    case HeaderAction::MusicPrev:
        if (m_musicTransportCb) m_musicTransportCb(MusicTransport::Previous);
        break;
    case HeaderAction::MusicPlayPause:
        if (m_musicTransportCb) m_musicTransportCb(MusicTransport::TogglePause);
        break;
    case HeaderAction::MusicNext:
        if (m_musicTransportCb) m_musicTransportCb(MusicTransport::Next);
        break;
    case HeaderAction::IconPopular: case HeaderAction::IconRecent:
    case HeaderAction::IconNew: case HeaderAction::IconAll: {
        const int order = (int)action - (int)HeaderAction::IconPopular;
        if (!isHeaderActionAvailable(action)) break;
        if (order == m_iconsFilterIndex) break;
        m_iconsFilterIndex = order;
        m_communityScrollRow = 0;
        m_communitySelectedId.clear();
        closeDetail();
        applySearchFilter();
        m_lastPreviewPrimeKey.clear();
        break;
    }
    }
}

// The Themes tab holds both catalogues; this flips which one the grid shows.
void ThemeShopScreen::setThemeCatalogAnimated(bool animated) {
    if (m_themeCatalogAnimated == animated)
        return;
    m_themeCatalogAnimated = animated;
    m_communityScrollRow = 0;
    m_communitySelectedId.clear();
    closeDetail();
    applySearchFilter();
    m_lastPreviewPrimeKey.clear();
}

const ThemeTransferState& ThemeShopScreen::catalogLoadState() const {
    return isIconTab() ? m_iconCatalogState : m_communityTransferState;
}

const ThemeTransferState& ThemeShopScreen::activeTransferState() const {
    return isIconTab() ? m_iconTransferState : m_packageTransferState;
}

bool ThemeShopScreen::isMusicTab() const {
    return m_tabIndex == 3;
}

// The Icons and Music tabs always use the banner layout, so header buttons,
// filters and hit-testing never move when a category is empty or its catalog
// changes during a session.
bool ThemeShopScreen::hasBannerArea() const {
    return isMusicTab() || isIconTab();
}

// Whether a published banner exists for the open tab (strip height only).
bool ThemeShopScreen::bannerVisible() const {
    if (!hasBannerArea()) return false;
    return BannerClient::instance().bannerCount(isMusicTab() ? "music" : "icons") > 0;
}

bool ThemeShopScreen::stepCataloguePage(int delta) {
    if (!usesCustomContentLayout() || m_detailOpen || !isFullyVisible())
        return false;
    const int before = currentPage();
    stepPage(delta);
    return before != currentPage();
}

// "61 temas - 4,5 GB para baixar - 7,3 GB no cartao", for whichever catalogue
// the open tab is showing.
//
// Both figures are worth having and they are far apart: the frames compress
// hard, so the download is a little over half of what lands on the card. Only
// entries that declare a size contribute -- an older index that never carried
// the field is reported as the themes it has, without a size claim invented on
// its behalf.
std::uint64_t ThemeShopScreen::installedThemeBytes(const std::string& installPath) const {
    if (installPath.empty())
        return 0;
    std::lock_guard<std::mutex> lk(m_installedSizes->mutex);
    auto it = m_installedSizes->bytes.find(installPath);
    return it == m_installedSizes->bytes.end() ? 0 : it->second;
}

// Uma medição por tema, na thread de trabalho, e o resultado fica.
//
// Um tema animado é uma pasta com centenas de quadros; somar isso com o
// desenho parado é a mesma travada que a capa personalizada causava. O tamanho
// aparece um instante depois de a aba abrir, e é o preço certo a pagar.
void ThemeShopScreen::measureInstalledThemes() {
    if (!m_threadPool)
        return;

    std::vector<std::string> pending;
    {
        std::lock_guard<std::mutex> lk(m_installedSizes->mutex);
        for (const auto& entry : m_allThemeShopEntries) {
            if (entry.installPath.empty())
                continue;
            if (m_installedSizes->bytes.count(entry.installPath))
                continue;
            if (!m_installedSizes->inFlight.insert(entry.installPath).second)
                continue;
            pending.push_back(entry.installPath);
        }
    }
    if (pending.empty())
        return;

    auto sizes = m_installedSizes;
    m_threadPool->submit([sizes, pending]() {
        for (const auto& path : pending) {
            std::uint64_t total = 0;
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it(path, ec), end;
                 it != end && !ec; it.increment(ec)) {
                if (it->is_regular_file(ec) && !ec)
                    total += (std::uint64_t)it->file_size(ec);
            }
            std::lock_guard<std::mutex> lk(sizes->mutex);
            sizes->bytes[path] = total;
            sizes->inFlight.erase(path);
        }
    });
}

// "4 temas - 512 MB no cartao". Só conta o que realmente ocupa espaço: os
// embutidos vêm dentro do próprio build e não têm caminho de instalação.
std::string ThemeShopScreen::installedThemeTotals() const {
    int measured = 0;
    std::uint64_t total = 0;
    for (const auto& entry : m_allThemeShopEntries) {
        const std::uint64_t bytes = installedThemeBytes(entry.installPath);
        if (bytes == 0)
            continue;
        ++measured;
        total += bytes;
    }
    if (measured == 0 || total == 0)
        return {};

    auto& i18n = nxui::I18n::instance();
    return std::to_string((int)m_allThemeShopEntries.size()) + " "
        + (m_allThemeShopEntries.size() == 1
               ? i18n.tr("themeshop.catalog.theme_one", "theme")
               : i18n.tr("themeshop.catalog.theme_many", "themes"))
        + " - " + formatBytes(total) + " " + i18n.tr("themeshop.catalog.on_card", "on the SD card");
}

std::string ThemeShopScreen::communityCatalogueTotals() const {
    if (isIconTab())
        return iconCatalogueTotals();
    const bool wantAnimated = m_themeCatalogAnimated;
    int themes = 0;
    std::uint64_t download = 0;
    std::uint64_t onCard = 0;
    for (const auto& entry : m_allCommunityEntries) {
        const bool fromOurs = (entry.catalogUrl == ThemeCatalogClient::kDefaultCatalogUrl ||
                               entry.catalogUrl == ThemeCatalogClient::kFallbackCatalogUrl);
        if (fromOurs != wantAnimated)
            continue;
        ++themes;
        download += entry.packageBytes;
        onCard   += entry.installedBytes;
    }
    if (themes == 0)
        return {};

    auto& i18n = nxui::I18n::instance();
    std::string line = std::to_string(themes) + " "
        + (themes == 1 ? i18n.tr("themeshop.catalog.theme_one", "theme")
                       : i18n.tr("themeshop.catalog.theme_many", "themes"));
    // Use the larger of download and on-card as a single "available" figure,
    // matching the target design's compact "N temas • X GB disponíveis".
    std::uint64_t available = std::max(download, onCard);
    if (available > 0)
        line += " \u2022 " + formatBytes(available) + " " + i18n.tr("themeshop.catalog.available", "available");
    return line;
}

std::string ThemeShopScreen::installedMusicTotals() const {
    auto& i18n = nxui::I18n::instance();
    std::string musicDir = YouTubeClient::musicDirectory();
    std::error_code ec;
    int songCount = 0;
    std::uint64_t totalBytes = 0;
    if (std::filesystem::is_directory(musicDir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(musicDir, ec)) {
            if (ec) { ec.clear(); continue; }
            if (!entry.is_regular_file(ec)) continue;
            std::string filename = entry.path().filename().string();
            if (filename.empty() || filename.front() == '.') continue;
            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext == ".mp3" || ext == ".ogg" || ext == ".wav") {
                ++songCount;
                std::error_code szEc;
                totalBytes += entry.file_size(szEc);
            }
        }
    }

    if (songCount == 0)
        return {};

    std::string countStr = std::to_string(songCount) + " "
        + (songCount == 1 ? i18n.tr("themeshop.music.song_one", "song")
                          : i18n.tr("themeshop.music.song_many", "songs"));
    return countStr + " - " + formatBytes(totalBytes) + " "
        + i18n.tr("themeshop.catalog.on_card", "on the SD card");
}

int ThemeShopScreen::currentEntryCount() const {
    if (isMusicTab())
        return (int)m_youTubeClient.trackCount();
    return isCommunityTab() ? (int)m_communityEntries.size() : (int)m_themeShopEntries.size();
}

int ThemeShopScreen::currentSelectedIndex() const {
    if (isMusicTab()) {
        const int slot = (int)m_youTubeClient.collection();
        return m_youTubeClient.collectionCount(m_youTubeClient.collection()) == 0
            ? -1
            : std::max(0, m_youTubeClient.indexOfId(m_musicSelectedId[slot]));
    }

    if (isCommunityTab()) {
        for (int i = 0; i < (int)m_communityEntries.size(); ++i) {
            if (m_communityEntries[i].id == m_communitySelectedId)
                return i;
        }
        return m_communityEntries.empty() ? -1 : 0;
    }

    for (int i = 0; i < (int)m_themeShopEntries.size(); ++i) {
        if (m_themeShopEntries[i].id == m_themeShopSelectedId)
            return i;
    }
    return m_themeShopEntries.empty() ? -1 : 0;
}

void ThemeShopScreen::setCurrentSelectedIndex(int idx) {
    int count = currentEntryCount();
    if (count <= 0)
        return;

    idx = std::clamp(idx, 0, count - 1);
    if (isMusicTab()) {
        YouTubeClient::TrackItem track;
        if (m_youTubeClient.getTrack((size_t)idx, track))
            m_musicSelectedId[(int)m_youTubeClient.collection()] = track.id;
    } else if (isCommunityTab())
        m_communitySelectedId = m_communityEntries[(size_t)idx].id;
    else
        m_themeShopSelectedId = m_themeShopEntries[(size_t)idx].id;
}

int ThemeShopScreen::pageCount() const {
    int count = currentEntryCount();
    return std::max(1, (count + kEntriesPerPage - 1) / kEntriesPerPage);
}

int ThemeShopScreen::currentPage() const {
    int count = currentEntryCount();
    if (count <= 0)
        return 0;
    return std::clamp(currentScrollRow() / kVisibleRows, 0, pageCount() - 1);
}

void ThemeShopScreen::setCurrentPage(int page) {
    int count = currentEntryCount();
    if (count <= 0) {
        currentScrollRowRef() = 0;
        return;
    }

    page = std::clamp(page, 0, pageCount() - 1);
    int target = std::min(count - 1, page * kEntriesPerPage);
    setCurrentSelectedIndex(target);
    currentScrollRowRef() = page * kVisibleRows;
}

void ThemeShopScreen::stepPage(int delta) {
    int before = currentPage();
    setCurrentPage(before + delta);
}

int ThemeShopScreen::currentScrollRow() const {
    if (isMusicTab())
        return m_musicScrollRow[(int)m_youTubeClient.collection()];
    return isCommunityTab() ? m_communityScrollRow : m_installedScrollRow;
}

int& ThemeShopScreen::currentScrollRowRef() {
    if (isMusicTab())
        return m_musicScrollRow[(int)m_youTubeClient.collection()];
    return isCommunityTab() ? m_communityScrollRow : m_installedScrollRow;
}

void ThemeShopScreen::ensureSelectionVisible() {
    int count = currentEntryCount();
    if (count <= 0) {
        currentScrollRowRef() = 0;
        return;
    }

    int& scrollRow = currentScrollRowRef();
    if (isMusicTab()) {
        // A rescan can move the selected song to another page: the page follows
        // the song (by id), the song does not jump to the page.
        const int at = m_youTubeClient.indexOfId(m_musicSelectedId[(int)m_youTubeClient.collection()]);
        if (at >= 0)
            scrollRow = (at / kEntriesPerPage) * kVisibleRows;
    }
    int maxPageScroll = std::max(0, (pageCount() - 1) * kVisibleRows);
    scrollRow = std::clamp(scrollRow, 0, maxPageScroll);

    int page = std::clamp(scrollRow / kVisibleRows, 0, pageCount() - 1);
    int pageStart = page * kEntriesPerPage;
    int pageEnd = std::min(count, pageStart + kEntriesPerPage);
    int selected = std::max(0, currentSelectedIndex());
    if (selected < pageStart || selected >= pageEnd)
        setCurrentSelectedIndex(std::min(count - 1, pageStart));
}

void ThemeShopScreen::openDetail() {
    if (currentEntryCount() <= 0)
        return;
    m_detailOpen = true;
    m_detailSheetAnim.setImmediate(0.f);
    m_detailSheetAnim.set(1.f, 0.22f, nxui::Easing::outCubic);
    m_detailFullscreen = false;
    m_detailFullscreenAnim.setImmediate(0.f);
    m_contentFocusArea = ContentFocusArea::Grid;
    m_detailButtonIndex = 0;
    m_detailScreenshotIndex = 0;
    m_detailPreviewButtonIndex = 0;
    m_detailFocusArea = (isCommunityTab() && detailScreenshotCount() > 0)
        ? DetailFocusArea::Preview
        : DetailFocusArea::Buttons;
    m_focusArea = FocusArea::Content;

    if (isCommunityTab())
        primeCommunityPreview(currentDetailCommunityPreviewPath());
}

void ThemeShopScreen::closeDetail() {
    m_musicDeleteArmedId.clear();
    m_detailOpen = false;
    m_detailSheetAnim.set(0.f, 0.16f, nxui::Easing::outCubic);
    m_detailFullscreen = false;
    m_detailFullscreenAnim.setImmediate(0.f);
    m_detailFocusArea = DetailFocusArea::Buttons;
    m_detailButtonIndex = 0;
    m_detailPreviewButtonIndex = 0;
    m_detailScreenshotIndex = 0;
    if (!m_iconTransferState.isRunning())
        m_iconTransferState.reset();
    if (!m_packageTransferState.isRunning()) {
        m_packageTransferState.reset();
        m_packageTransferThemeId.clear();
        m_packageTransferInstallMode = false;
    }
}

// Um pacote baixado vira um preset com id "package:<id do catálogo>". A pasta
// de instalação também usa o id do catálogo, então a ligação entre as duas
// listas é essa e não depende do nome, que o autor do tema pode mudar.
const ThemeShopScreen::ThemeShopEntry*
ThemeShopScreen::installedEntryForCatalogue(const std::string& catalogueId) const {
    if (catalogueId.empty())
        return nullptr;
    const std::string packaged = "package:" + catalogueId;
    for (const auto& entry : m_allThemeShopEntries) {
        if (entry.id == packaged || entry.id == catalogueId)
            return &entry;
    }
    return nullptr;
}

int ThemeShopScreen::detailButtonCount() const {
    if (isMusicTab()) {
        YouTubeClient::TrackItem track;
        if (!selectedMusicTrack(track))
            return 0;
        const auto caps = music::capabilitiesFor(track);
        return (caps.canPlay || caps.canDownload || track.isDownloading ? 1 : 0) + (caps.canRemove ? 1 : 0);
    }

    if (isIconTab()) {
        const auto* entry = selectedCommunityThemeEntry();
        if (!entry)
            return 0;
        if (entry->builtin)
            return 1;
        if (installedIconPack(entry->id) && iconPackHasUpdate(*entry))
            return 3; // Update, Apply current version, Remove
        return 2; // installed: Apply + Remove; not installed: Install + Download + Apply
    }

    if (isCommunityTab())
        return selectedCommunityThemeEntry() ? 2 : 0;

    const auto* entry = selectedThemeShopEntry();
    if (!entry)
        return 0;
    return entry->removable ? 2 : 1;
}

void ThemeShopScreen::activateDetailButton(int buttonIndex) {
    auto& i18n = nxui::I18n::instance();

    if (isMusicTab()) {
        YouTubeClient::TrackItem track;
        if (!selectedMusicTrack(track))
            return;
        const auto caps = music::capabilitiesFor(track);
        const bool hasPrimary = caps.canPlay || caps.canDownload || track.isDownloading;
        if (buttonIndex == 0 && hasPrimary) {
            activateMusicPrimary(track);
            if (!track.isDownloading && !caps.canPlay)
                closeDetail(); // a download hands over to the progress dialog
            return;
        }
        if (caps.canRemove && buttonIndex == (hasPrimary ? 1 : 0))
            removeMusicTrack(track);
        return;
    }
    if (isIconTab()) {
        const auto* entry = selectedCommunityThemeEntry();
        if (!entry)
            return;
        if (m_iconTransferState.isRunning()) {
            requestToast(i18n.tr("themeshop.community.transfer_busy",
                                 "Another theme transfer is already running."), 2.5f);
            return;
        }
        const std::string id = entry->id;
        if (entry->builtin) {
            closeDetail();
            if (m_iconPackApplyCb) m_iconPackApplyCb(std::string());
            requestToast(i18n.tr("iconstore.applied", "Icons applied."), 2.f);
            return;
        }
        if (installedIconPack(id) && iconPackHasUpdate(*entry)) {
            // Updating the pack in use switches the icons live. The already
            // installed revision can also be applied without downloading.
            if (buttonIndex == 0) {
                startIconInstall(id, false);
            } else if (buttonIndex == 1) {
                closeDetail();
                if (m_iconPackApplyCb) m_iconPackApplyCb(id);
                requestToast(i18n.tr("iconstore.applied", "Icons applied."), 2.f);
            } else if (buttonIndex == 2) {
                closeDetail();
                startIconRemove(id);
            }
            return;
        }
        if (installedIconPack(id)) {
            closeDetail();
            if (buttonIndex == 0) {
                if (m_iconPackApplyCb) m_iconPackApplyCb(id);
                requestToast(i18n.tr("iconstore.applied", "Icons applied."), 2.f);
            } else {
                startIconRemove(id);
            }
            return;
        }
        if (entry->package.empty())
            return;
        startIconInstall(id, buttonIndex == 1);
        return;
    }

    if (isCommunityTab()) {
        const auto* entry = selectedCommunityThemeEntry();
        if (!entry)
            return;

        if (m_packageTransferState.isRunning()) {
            requestToast(i18n.tr("themeshop.community.transfer_busy",
                                 "Another theme transfer is already running."),
                         2.5f);
            return;
        }

        std::string themeId = entry->id;
        // Já instalado: baixar de novo não é o que alguém quer daqui, e era a
        // única coisa oferecida. As ações passam a ser as mesmas da aba de
        // instalados, sobre o preset que o pacote virou.
        if (const auto* installed = installedEntryForCatalogue(themeId)) {
            const std::string presetId = installed->id;
            clearCommunityPreviewCache();
            m_lastPreviewPrimeKey.clear();
            closeDetail();
            if (buttonIndex == 0) {
                if (m_themeShopApplyCb) m_themeShopApplyCb(presetId);
            } else if (buttonIndex == 1) {
                if (m_themeShopDeleteCb) m_themeShopDeleteCb(presetId);
            }
            return;
        }

        // The preview stays on screen while the download runs (see
        // setPackageTransferState for when it is released).
        if (buttonIndex == 0) {
            if (m_themeShopDownloadCb) {
                m_themeShopDownloadCb(themeId);
            } else {
                requestToast(i18n.tr("themeshop.community.install_pending", "Install flow is not wired yet."), 2.5f);
            }
        } else if (buttonIndex == 1) {
            if (m_themeShopDownloadInstallCb) {
                m_themeShopDownloadInstallCb(themeId);
            } else {
                requestToast(i18n.tr("themeshop.community.download_apply_pending", "Download + apply flow is not wired yet."), 2.5f);
            }
        }
        return;
    }

    const auto* entry = selectedThemeShopEntry();
    if (!entry)
        return;

    std::string themeId = entry->id;
    bool removable = entry->removable;
    closeDetail();
    if (buttonIndex == 0) {
        if (m_themeShopApplyCb)
            m_themeShopApplyCb(themeId);
    } else if (buttonIndex == 1 && removable) {
        if (m_themeShopDeleteCb)
            m_themeShopDeleteCb(themeId);
    }
}

void ThemeShopScreen::updateCustomContent(float dt) {
    if (m_omniTabRebuildPending) {
        // Requested by an OmniLaunch row; done here, outside its callback.
        m_omniTabRebuildPending = false;
        rebuildCurrentTab();
    }
    // A music download finishing while another tab is open still hides the
    // progress dialog and reports its result.
    finishMusicDownloads();
    // An icon download finishing while another tab is open still applies.
    if (!isIconTab())
        pollIconStore();
    if (!usesCustomContentLayout())
        return;

    m_detailSheetAnim.update(std::min(dt, 0.03f));
    m_detailFullscreenAnim.update(std::min(dt, 0.03f));

    if (!m_showing) {
        closeDetail();
        clearCommunityPreviewCache();
        m_lastPreviewPrimeKey.clear();
        return;
    }

    if (isCommunityTab())
        syncFinishedCommunityPreviewLoads();
    else {
        parkCommunityPreviews();
        m_lastPreviewPrimeKey.clear();
    }

    if (isIconTab())
        syncFinishedIconPreviewLoads();

    // The installed grid asks for its covers from inside the frame; the worker
    // that reads and decodes one answers here, on the thread allowed to upload.
    syncFinishedInstalledPreviewLoads();

    if (isMusicTab()) {
        m_youTubeClient.updateThumbnailTextures();
        m_youTubeClient.trimThumbnailCache();
        updateMusicState();
    }

    BannerClient::instance().updateTextures();
    {
        const std::string bannerTab = isMusicTab() ? "music" : "icons";
        const bool bannerTabVisible = isMusicTab() || isIconTab();
        // First access loads the persisted catalog; a stale one refreshes
        // (10 minutes) while a banner tab is shown. Never while it is closed.
        BannerClient::instance().tick(bannerTabVisible && m_showing);
        if (bannerTabVisible) {
            const auto items = BannerClient::instance().getBanners(bannerTab);
            if (items.empty()) {
                m_activeBannerIndex = 0;
                m_bannerTimer = 0.f;
            } else {
                // A catalog change may shrink the list under the active index.
                m_activeBannerIndex %= (int)items.size();
                m_bannerTimer += dt;
                if (m_bannerTimer >= 6.0f) {
                    // Hold the current banner until the next one is on the GPU.
                    const auto& next = items[(size_t)((m_activeBannerIndex + 1) % (int)items.size())];
                    if (items.size() == 1 || BannerClient::instance().imageSettled(next)) {
                        m_bannerTimer = 0.f;
                        ++m_activeBannerIndex;
                    }
                }
            }
        }
    }

    m_headerButtonIndex = std::clamp(m_headerButtonIndex, 0, std::max(0, headerButtonCount() - 1));

    if (m_lastCustomTabIndex != m_tabIndex) {
        // Themes and Icons share the catalogue grid state: keep each one's
        // place when moving between them.
        auto catalogSlot = [](int tab) { return tab == 1 ? 0 : tab == 2 ? 1 : -1; };
        if (const int was = catalogSlot(m_lastCustomTabIndex); was >= 0) {
            m_catalogSelectedId[was] = m_communitySelectedId;
            m_catalogScrollRow[was] = m_communityScrollRow;
        }
        if (const int now = catalogSlot(m_tabIndex); now >= 0) {
            m_communitySelectedId = m_catalogSelectedId[now];
            m_communityScrollRow = m_catalogScrollRow[now];
            parkCommunityPreviews();
            m_lastPreviewPrimeKey.clear(); // request this tab's previews now
        }
        m_lastCustomTabIndex = m_tabIndex;
        m_contentFocusArea = ContentFocusArea::Grid;
        closeDetail();

        // Both catalogue tabs read one merged list and are told apart by which
        // index each entry came from -- and that split happens in the filter.
        // Without re-running it here the list stayed as whatever the previous
        // tab produced, so Community and Animated showed each other's themes
        // until somebody pressed refresh.
        applySearchFilter();
    }

    if (currentEntryCount() <= 0) {
        // An empty list used to push focus onto the tab bar, which put the
        // refresh button out of reach of the controller: the one screen where
        // refresh is the only useful action was the one where only touch could
        // press it. So focus is allowed to stay in the content area, landing on
        // the header instead of on a grid with nothing in it.
        //
        // Allowed, not forced. Forcing it stole focus back from the tab bar on
        // every frame while a catalogue was still loading, which read as the
        // selector being stuck between tabs until the download finished.
        if (m_focusArea == FocusArea::Content && m_contentFocusArea != ContentFocusArea::Header) {
            m_contentFocusArea = ContentFocusArea::Header;
            m_headerButtonIndex = defaultHeaderIndex();
        }
        currentScrollRowRef() = 0;
        closeDetail();
        if (isCommunityTab()) {
            clearCommunityPreviewCache();
            m_lastPreviewPrimeKey.clear();
        }
        return;
    }

    ensureSelectionVisible();

    if (isCommunityTab() && !activeTransferState().isRunning()) {
        clampDetailScreenshotIndex();
        int previewButtonCount = detailScreenshotCount() > 0 ? 1 : 0;
        if (previewButtonCount <= 0) {
            m_detailPreviewButtonIndex = 0;
            if (m_detailFocusArea == DetailFocusArea::Preview)
                m_detailFocusArea = DetailFocusArea::Buttons;
        } else {
            m_detailPreviewButtonIndex = 0;
        }
        std::string primeKey = std::to_string(m_communityRevision)
            + "|" + m_communitySelectedId
            + "|" + std::to_string(m_communityScrollRow)
            + "|" + std::to_string(m_detailOpen ? 1 : 0)
            // A tela cheia pede outra imagem que o detalhe -- a folha grande no
            // lugar da pequena -- e nao constava aqui. Sem isso a chave nao
            // mudava ao expandir, primeVisibleCommunityPreviews nao rodava, e a
            // folha HD ficava em Idle: nunca pedida, e por isso "captura
            // indisponivel" para sempre.
            //
            // Medido no console: "tela cheia pede .../preview_sheet_hd.jpg
            // (estado=0 celulas=5x4)" -- estado 0 e Idle.
            + "|" + std::to_string(m_detailFullscreen ? 1 : 0)
            + "|" + std::to_string(m_detailScreenshotIndex);
        if (primeKey != m_lastPreviewPrimeKey) {
            m_lastPreviewPrimeKey = std::move(primeKey);
            trimCommunityPreviewCache();
            primeVisibleCommunityPreviews();
        } else {
            // Tambem sem nada mudar. A poda so acontecia quando a chave mudava,
            // entao quem abria a aba e esperava as previas carregarem nunca
            // podava nada -- e e exatamente ai que elas chegam. A sessao que
            // derrubou o menu teve zero podas.
            m_previewTrimTimer += dt;
            if (m_previewTrimTimer >= 1.f) {
                m_previewTrimTimer = 0.f;
                trimCommunityPreviewCache();
                // A page can require more previews than the concurrent download
                // limit. Revisit idle slots after earlier requests complete.
                if (isCommunityTab()) primeVisibleCommunityPreviews();
            }
        }
    } else if (isCommunityTab()) {
        // A transfer is running: keep what is loaded and finish the uploads
        // already under way, but start no new downloads beside it. This used
        // to clear the cache on every frame of the transfer.
        syncFinishedCommunityPreviewLoads();
    }
}

// The card pressed is still that song: a background scan may have reordered the list.
bool ThemeShopScreen::musicTouchStillValid(int index) const {
    YouTubeClient::TrackItem now;
    return !m_musicTouchId.empty() && m_youTubeClient.getTrack((size_t)index, now) && now.id == m_musicTouchId;
}

bool ThemeShopScreen::handleCustomPressA() {
    if (m_focusArea == FocusArea::Tabs) {
        if (currentEntryCount() > 0) {
            m_focusArea = FocusArea::Content;
            m_contentFocusArea = ContentFocusArea::Grid;
            if (m_navSfxCb) m_navSfxCb();
            return true;
        }

        if (headerButtonCount() > 0) {
            m_focusArea = FocusArea::Content;
            m_contentFocusArea = ContentFocusArea::Header;
            m_headerButtonIndex = defaultHeaderIndex();
            if (m_navSfxCb) m_navSfxCb();
            return true;
        }
        return false;
    }

    if (!m_detailOpen && m_contentFocusArea == ContentFocusArea::Header) {
        runHeaderAction(headerActionAt(m_headerButtonIndex));
        if (m_activateSfxCb) m_activateSfxCb();
        return true;
    }

    if (!m_detailOpen && m_contentFocusArea == ContentFocusArea::Pager) {
        int before = currentPage();
        if (m_pageButtonIndex == 0)
            stepPage(-1);
        else
            stepPage(1);
        if (before != currentPage() && m_navSfxCb)
            m_navSfxCb();
        return true;
    }

    if (m_detailOpen) {
        if (m_detailFullscreen) {
            m_detailFullscreen = false;
            m_detailFullscreenAnim.set(0.f, 0.16f, nxui::Easing::outQuad);
            if (m_activateSfxCb) m_activateSfxCb();
            return true;
        }

        if (isCommunityTab() && m_detailFocusArea == DetailFocusArea::Preview && detailScreenshotCount() > 0) {
            m_detailFullscreen = true;
            m_detailFullscreenAnim.set(1.f, 0.18f, nxui::Easing::outCubic);
            if (m_activateSfxCb) m_activateSfxCb();
            return true;
        }

        activateDetailButton(m_detailButtonIndex);
        if (m_activateSfxCb) m_activateSfxCb();
        return true;
    }

    if (currentEntryCount() > 0) {
        openDetail();
        if (m_activateSfxCb) m_activateSfxCb();
        return true;
    }

    return false;
}

void ThemeShopScreen::currentAccessibilityParts(std::string& context,
                                                std::string& position,
                                                std::string& summary,
                                                bool& forceRepeat) const {
    if (!usesCustomContentLayout()) {
        TabbedOverlayScreen::currentAccessibilityParts(context, position, summary, forceRepeat);
        return;
    }

    context.clear();
    position.clear();
    summary.clear();
    forceRepeat = false;

    if (m_tabIndex < 0 || m_tabIndex >= (int)m_tabs.size())
        return;

    auto& i18n = nxui::I18n::instance();
    const std::string tabName = m_tabs[(size_t)m_tabIndex].name;
    if (m_focusArea == FocusArea::Tabs) {
        context = i18n.tr("accessibility.context.themes", "Themes");
        if (m_accessibilitySpeakPosition) {
            position = std::to_string(m_tabIndex + 1) + " "
                     + i18n.tr("accessibility.context.of", "of") + " "
                     + std::to_string((int)m_tabs.size());
        }
        summary = i18n.tr("accessibility.settings.tab_prefix", "Tab") + " " + tabName;
        if (m_accessibilitySpeakHints)
            summary += ". " + i18n.tr("accessibility.settings.tab_actions", "A or right to enter. Up and down to change tab. B to close.");
        return;
    }

    context = tabName;

    if (m_detailOpen) {
        std::string themeName;
        std::string author;
        if (isMusicTab()) {
            YouTubeClient::TrackItem track;
            if (selectedMusicTrack(track)) {
                themeName = track.title;
                author = track.author;
            }
        } else if (isCommunityTab()) {
            if (const auto* entry = selectedCommunityThemeEntry()) {
                themeName = entry->name;
                author = entry->author;
            }
        } else if (const auto* entry = selectedThemeShopEntry()) {
            themeName = entry->name;
            author = entry->author;
        }
        if (themeName.empty())
            themeName = i18n.tr("settings.tabs.theme", "Theme");

        if (m_detailFullscreen) {
            summary = i18n.tr("themeshop.accessibility.fullscreen_preview", "Fullscreen preview")
                    + ". " + themeName;
            if (m_accessibilitySpeakHints)
                summary += ". " + i18n.tr("themeshop.accessibility.fullscreen_actions", "B to close the preview.");
            return;
        }

        std::string area = (m_detailFocusArea == DetailFocusArea::Preview)
            ? i18n.tr("themeshop.accessibility.preview_area", "Preview")
            : i18n.tr("themeshop.accessibility.actions_area", "Actions");
        summary = i18n.tr("themeshop.accessibility.detail", "Detail")
                + ". " + themeName + ". " + area;
        if (!author.empty())
            summary += ". " + i18n.tr("themeshop.accessibility.author", "Author") + ": " + author;
        if (m_accessibilitySpeakHints)
            summary += ". " + i18n.tr("themeshop.accessibility.detail_actions", "Left and right to change control. A to confirm. B to go back.");
        return;
    }

    if (m_contentFocusArea == ContentFocusArea::Header && isMusicTab()) {
        switch (headerActionAt(m_headerButtonIndex)) {
        case HeaderAction::MusicLibrary: summary = i18n.tr("themeshop.music.filter_library", "Library"); break;
        case HeaderAction::MusicResults: summary = i18n.tr("themeshop.music.filter_results", "Results"); break;
        case HeaderAction::MusicRecent: summary = i18n.tr("themeshop.music.filter_recent", "Recent"); break;
        case HeaderAction::MusicPrev: summary = i18n.tr("themeshop.music.prev", "Previous song"); break;
        case HeaderAction::MusicPlayPause:
            summary = m_musicState.paused ? i18n.tr("themeshop.music.resume", "Resume")
                                          : i18n.tr("themeshop.music.pause", "Pause");
            break;
        case HeaderAction::MusicNext: summary = i18n.tr("themeshop.music.next", "Next song"); break;
        default: summary = i18n.tr("themeshop.accessibility.search_bar", "Search bar"); break;
        }
        if (m_accessibilitySpeakHints)
            summary += ". " + i18n.tr("themeshop.accessibility.header_actions", "Left and right to choose. A to confirm. Down to the grid.");
        return;
    }

    if (m_contentFocusArea == ContentFocusArea::Header) {
        summary = isCommunityTab()
            ? i18n.tr("themeshop.accessibility.search_refresh", "Search and refresh")
            : i18n.tr("themeshop.accessibility.search_bar", "Search bar");
        if (m_accessibilitySpeakHints) {
            summary += ". " + (isCommunityTab()
                ? i18n.tr("themeshop.accessibility.header_actions", "Left and right to choose. A to confirm. Down to the grid.")
                : i18n.tr("themeshop.accessibility.search_actions", "A to search. Down to the grid."));
        }
        return;
    }

    if (m_contentFocusArea == ContentFocusArea::Pager) {
        summary = i18n.tr("themeshop.accessibility.pagination", "Pagination");
        if (m_accessibilitySpeakHints)
            summary += ". " + i18n.tr("themeshop.accessibility.pagination_actions", "Left and right to change button. A to change page. Up to the grid.");
        return;
    }

    std::string themeName;
    std::string detail;
    if (isMusicTab()) {
        YouTubeClient::TrackItem track;
        if (selectedMusicTrack(track)) {
            themeName = track.title;
            detail = track.author;
            if (track.isDownloading)
                detail += (detail.empty() ? "" : ", ") + i18n.tr("themeshop.music.downloading", "Downloading...");
            else if (track.isDownloaded)
                detail += (detail.empty() ? "" : ", ") + i18n.tr("themeshop.music.downloaded", "Downloaded");
            if (m_musicState.active && m_musicState.path == track.localFilePath && !track.localFilePath.empty())
                detail += ", " + i18n.tr("themeshop.music.now_playing", "Playing");
        }
    } else if (isCommunityTab()) {
        if (const auto* entry = selectedCommunityThemeEntry()) {
            themeName = entry->name;
            detail = entry->author;
        }
    } else if (const auto* entry = selectedThemeShopEntry()) {
        themeName = entry->name;
        detail = entry->source;
        if (entry->active)
            detail = detail.empty() ? "Actif" : detail + ", actif";
    }

    if (themeName.empty())
        themeName = i18n.tr("themeshop.accessibility.no_theme", "No theme");

    summary = themeName;
    if (!detail.empty())
        summary += ". " + detail;
    if (m_accessibilitySpeakPosition) {
        const int count = currentEntryCount();
        const int selected = currentSelectedIndex();
        if (selected >= 0 && count > 0) {
            position = std::to_string(selected + 1) + " "
                     + i18n.tr("accessibility.context.of", "of") + " "
                     + std::to_string(count);
        }
    }
    if (m_accessibilitySpeakHints)
        summary += ". " + i18n.tr("themeshop.accessibility.grid_actions", "Directional pad to navigate. A to open details. B to return to tabs.");
}

std::string ThemeShopScreen::currentAccessibilitySummary() const {
    std::string context;
    std::string position;
    std::string summary;
    bool forceRepeat = false;
    currentAccessibilityParts(context, position, summary, forceRepeat);
    std::string out = context;
    if (!summary.empty())
        out += (out.empty() ? "" : ". ") + summary;
    if (!position.empty())
        out += (out.empty() ? "" : ". ") + position;
    return out;
}

bool ThemeShopScreen::handleCustomPressB() {
    if (m_detailFullscreen) {
        m_detailFullscreen = false;
        m_detailFullscreenAnim.set(0.f, 0.16f, nxui::Easing::outQuad);
        if (m_closeSfxCb) m_closeSfxCb();
        return true;
    }

    if (m_detailOpen) {
        closeDetail();
        if (m_closeSfxCb) m_closeSfxCb();
        return true;
    }

    if (m_focusArea == FocusArea::Content) {
        m_focusArea = FocusArea::Tabs;
        if (m_navSfxCb) m_navSfxCb();
        return true;
    }

    return false;
}

bool ThemeShopScreen::handleCustomPressX() {
    bool handled = promptSearchQuery();
    if (handled && m_activateSfxCb)
        m_activateSfxCb();
    return handled;
}

std::string ThemeShopScreen::describeFocusState() const {
    if (m_focusArea == FocusArea::Tabs)
        return "Tabs";
    if (m_contentFocusArea == ContentFocusArea::Grid)
        return "Grid:" + std::to_string(currentSelectedIndex());
    if (m_contentFocusArea == ContentFocusArea::Pager)
        return "Pager:" + std::to_string(m_pageButtonIndex);
    if (m_contentFocusArea == ContentFocusArea::Header) {
        const auto actions = headerActions();
        if (m_headerButtonIndex >= 0 && m_headerButtonIndex < (int)actions.size()) {
            switch (actions[(size_t)m_headerButtonIndex]) {
            case HeaderAction::ShowAnimated: return "Header:ShowAnimated";
            case HeaderAction::ShowStatic: return "Header:ShowStatic";
            case HeaderAction::Refresh: return "Header:Refresh";
            case HeaderAction::Search: return "Header:Search";
            case HeaderAction::IconPopular: return "Header:IconPopular";
            case HeaderAction::IconRecent: return "Header:IconRecent";
            case HeaderAction::IconNew: return "Header:IconNew";
            case HeaderAction::IconAll: return "Header:IconAll";
            case HeaderAction::MusicLibrary: return "Header:MusicLibrary";
            case HeaderAction::MusicResults: return "Header:MusicResults";
            case HeaderAction::MusicRecent: return "Header:MusicRecent";
            case HeaderAction::MusicPrev: return "Header:MusicPrev";
            case HeaderAction::MusicPlayPause: return "Header:MusicPlayPause";
            case HeaderAction::MusicNext: return "Header:MusicNext";
            }
        }
        return "Header:" + std::to_string(m_headerButtonIndex);
    }
    return "Unknown";
}

bool ThemeShopScreen::handleCustomNavUp() {
    std::string before = describeFocusState();
    auto logTransition = [&](const char* input) {
        std::string after = describeFocusState();
        if (before != after) {
            DebugLog::log("[shop-nav] tab=%s input=%s before=%s after=%s",
                          isIconTab() ? "icons" : isThemesTab() ? "themes" : "other",
                          input, before.c_str(), after.c_str());
        }
    };

    if (m_detailFullscreen)
        return true;
    if (m_detailOpen) {
        if (isCommunityTab() && m_detailFocusArea == DetailFocusArea::Buttons && detailScreenshotCount() > 0) {
            m_detailFocusArea = DetailFocusArea::Preview;
            if (m_navSfxCb) m_navSfxCb();
        }
        return true;
    }
    if (m_focusArea != FocusArea::Content)
        return false;

    if (m_contentFocusArea == ContentFocusArea::Header) {
        if (isIconTab()) {
            if (m_headerButtonIndex < 4) {
                m_headerButtonIndex = (m_headerButtonIndex >= 2) ? 5 : 4;
                if (m_navSfxCb) m_navSfxCb();
            }
            logTransition("UP");
            return true;
        } else if (isMusicTab()) {
            // Up from a filter or a transport button reaches Search; from Search
            // there is nothing above it.
            const int search = musicHeaderIndexOf(HeaderAction::Search);
            if (search >= 0 && m_headerButtonIndex != search)
                m_headerButtonIndex = search;
        } else if ((isThemesTab() || m_tabIndex == 0) && m_headerButtonIndex < 2) {
            m_headerButtonIndex = isThemesTab() ? m_headerButtonIndex + 2 : 2;
        } else {
            m_focusArea = FocusArea::Tabs;
        }
        if (m_navSfxCb) m_navSfxCb();
        logTransition("UP");
        return true;
    }

    if (m_contentFocusArea == ContentFocusArea::Pager) {
        if (currentEntryCount() > 0) {
            m_contentFocusArea = ContentFocusArea::Grid;
            int pageStart = currentPage() * kEntriesPerPage;
            int target = std::min(currentEntryCount() - 1,
                                  pageStart + (kVisibleRows - 1) * kGridCols + m_pageButtonIndex);
            setCurrentSelectedIndex(target);
            ensureSelectionVisible();
        }
        if (m_navSfxCb) m_navSfxCb();
        logTransition("UP");
        return true;
    }

    int count = currentEntryCount();
    if (count <= 0) {
        logTransition("UP");
        return true;
    }

    int selected = std::max(0, currentSelectedIndex());
    int pageStart = currentPage() * kEntriesPerPage;
    if (selected - kGridCols >= pageStart) {
        setCurrentSelectedIndex(selected - kGridCols);
        ensureSelectionVisible();
    } else {
        m_contentFocusArea = ContentFocusArea::Header;
        if (isIconTab()) {
            const int col = selected % kGridCols;
            if (col == 0) {
                int target = 0;
                while (target < 4 && !isHeaderActionAvailable(headerActionAt(target))) {
                    ++target;
                }
                m_headerButtonIndex = std::min(3, target);
            } else {
                int target = 3;
                while (target > 0 && !isHeaderActionAvailable(headerActionAt(target))) {
                    --target;
                }
                m_headerButtonIndex = target;
            }
        } else if (isMusicTab()) {
            // The grid's top row lands on the active collection's filter.
            m_headerButtonIndex = defaultHeaderIndex();
        } else {
            const int n = headerButtonCount();
            m_headerButtonIndex = (isThemesTab() || m_tabIndex == 0)
                ? selected % kGridCols
                : std::clamp(n - 2 + selected % kGridCols, 0, std::max(0, n - 1));
        }
    }
    if (m_navSfxCb) m_navSfxCb();
    logTransition("UP");
    return true;
}

bool ThemeShopScreen::handleCustomNavDown() {
    std::string before = describeFocusState();
    auto logTransition = [&](const char* input) {
        std::string after = describeFocusState();
        if (before != after) {
            DebugLog::log("[shop-nav] tab=%s input=%s before=%s after=%s",
                          isIconTab() ? "icons" : isThemesTab() ? "themes" : "other",
                          input, before.c_str(), after.c_str());
        }
    };

    if (m_detailFullscreen)
        return true;
    if (m_detailOpen) {
        if (isCommunityTab() && m_detailFocusArea == DetailFocusArea::Preview && detailButtonCount() > 0) {
            m_detailFocusArea = DetailFocusArea::Buttons;
            if (m_navSfxCb) m_navSfxCb();
        }
        return true;
    }
    if (m_focusArea != FocusArea::Content)
        return false;

    if (m_contentFocusArea == ContentFocusArea::Header) {
        if (isIconTab()) {
            if (m_headerButtonIndex >= 4) {
                int target = (m_headerButtonIndex == 4) ? 2 : 3;
                while (target >= 0 && !isHeaderActionAvailable(headerActionAt(target))) {
                    --target;
                }
                if (target >= 0) {
                    m_headerButtonIndex = target;
                } else if (currentEntryCount() > 0) {
                    m_contentFocusArea = ContentFocusArea::Grid;
                    int targetCard = std::min(currentEntryCount() - 1, currentPage() * kEntriesPerPage + 1);
                    setCurrentSelectedIndex(targetCard);
                    ensureSelectionVisible();
                }
            } else if (currentEntryCount() > 0) {
                m_contentFocusArea = ContentFocusArea::Grid;
                const int column = (m_headerButtonIndex >= 2) ? 1 : 0;
                const int target = std::min(currentEntryCount() - 1, currentPage() * kEntriesPerPage + column);
                setCurrentSelectedIndex(target);
                ensureSelectionVisible();
            }
        } else if (isMusicTab() && headerActionAt(m_headerButtonIndex) == HeaderAction::Search) {
            // Search sits above the filters: Down returns to the active one.
            m_headerButtonIndex = defaultHeaderIndex();
        } else if ((isThemesTab() || m_tabIndex == 0) && m_headerButtonIndex >= 2) {
            m_headerButtonIndex = isThemesTab() ? m_headerButtonIndex - 2 : 1;
        } else if (currentEntryCount() > 0) {
            m_contentFocusArea = ContentFocusArea::Grid;
            const int column = (isThemesTab() || m_tabIndex == 0) ? m_headerButtonIndex : 0;
            const int target = std::min(currentEntryCount() - 1, currentPage() * kEntriesPerPage + column);
            setCurrentSelectedIndex(target);
            ensureSelectionVisible();
        }
        if (m_navSfxCb) m_navSfxCb();
        logTransition("DOWN");
        return true;
    }

    if (m_contentFocusArea == ContentFocusArea::Pager) {
        logTransition("DOWN");
        return true;
    }

    int count = currentEntryCount();
    if (count <= 0) {
        logTransition("DOWN");
        return true;
    }

    int selected = std::max(0, currentSelectedIndex());
    int pageEnd = std::min(count, (currentPage() + 1) * kEntriesPerPage);
    if (selected + kGridCols < pageEnd) {
        setCurrentSelectedIndex(selected + kGridCols);
        ensureSelectionVisible();
        if (m_navSfxCb) m_navSfxCb();
    } else {
        m_contentFocusArea = ContentFocusArea::Pager;
        m_pageButtonIndex = std::clamp(selected % kGridCols, 0, 1);
        if (m_navSfxCb) m_navSfxCb();
    }
    logTransition("DOWN");
    return true;
}

bool ThemeShopScreen::handleCustomNavLeft() {
    std::string before = describeFocusState();
    auto logTransition = [&](const char* input) {
        std::string after = describeFocusState();
        if (before != after) {
            DebugLog::log("[shop-nav] tab=%s input=%s before=%s after=%s",
                          isIconTab() ? "icons" : isThemesTab() ? "themes" : "other",
                          input, before.c_str(), after.c_str());
        }
    };

    if (m_detailFullscreen) {
        int beforeShot = m_detailScreenshotIndex;
        stepDetailScreenshot(-1);
        if (beforeShot != m_detailScreenshotIndex && m_navSfxCb) m_navSfxCb();
        return true;
    }

    if (m_detailOpen) {
        if (isCommunityTab() && m_detailFocusArea == DetailFocusArea::Preview) {
            int beforeShot = m_detailScreenshotIndex;
            stepDetailScreenshot(-1);
            if (beforeShot != m_detailScreenshotIndex && m_navSfxCb) m_navSfxCb();
            return true;
        }

        if (m_detailButtonIndex > 0) {
            --m_detailButtonIndex;
            if (m_navSfxCb) m_navSfxCb();
        }
        return true;
    }

    if (m_focusArea != FocusArea::Content)
        return false;

    if (m_contentFocusArea == ContentFocusArea::Header) {
        if (isIconTab()) {
            int prev = m_headerButtonIndex - 1;
            while (prev >= 0 && !isHeaderActionAvailable(headerActionAt(prev))) {
                --prev;
            }
            if (prev >= 0) {
                m_headerButtonIndex = prev;
            } else {
                m_focusArea = FocusArea::Tabs;
            }
        } else if (isMusicTab() && headerActionAt(m_headerButtonIndex) == HeaderAction::Search) {
            // Search is its own spot above the filters; Left goes to the tabs.
            m_focusArea = FocusArea::Tabs;
        } else {
            if (m_headerButtonIndex > 0) {
                --m_headerButtonIndex;
            } else {
                m_focusArea = FocusArea::Tabs;
            }
        }
        if (m_navSfxCb) m_navSfxCb();
        logTransition("LEFT");
        return true;
    }

    if (m_contentFocusArea == ContentFocusArea::Pager) {
        if (m_pageButtonIndex > 0)
            --m_pageButtonIndex;
        else
            m_focusArea = FocusArea::Tabs;
        if (m_navSfxCb) m_navSfxCb();
        logTransition("LEFT");
        return true;
    }

    int count = currentEntryCount();
    if (count <= 0) {
        logTransition("LEFT");
        return true;
    }

    int selected = std::max(0, currentSelectedIndex());
    if (selected % kGridCols > 0) {
        setCurrentSelectedIndex(selected - 1);
    } else {
        m_focusArea = FocusArea::Tabs;
    }
    if (m_navSfxCb) m_navSfxCb();
    logTransition("LEFT");
    return true;
}

bool ThemeShopScreen::handleCustomNavRight() {
    std::string before = describeFocusState();
    auto logTransition = [&](const char* input) {
        std::string after = describeFocusState();
        if (before != after) {
            DebugLog::log("[shop-nav] tab=%s input=%s before=%s after=%s",
                          isIconTab() ? "icons" : isThemesTab() ? "themes" : "other",
                          input, before.c_str(), after.c_str());
        }
    };

    if (m_detailFullscreen) {
        int beforeShot = m_detailScreenshotIndex;
        stepDetailScreenshot(1);
        if (beforeShot != m_detailScreenshotIndex && m_navSfxCb) m_navSfxCb();
        return true;
    }

    if (m_detailOpen) {
        if (isCommunityTab() && m_detailFocusArea == DetailFocusArea::Preview) {
            int beforeShot = m_detailScreenshotIndex;
            stepDetailScreenshot(1);
            if (beforeShot != m_detailScreenshotIndex && m_navSfxCb) m_navSfxCb();
            return true;
        }

        if (m_detailButtonIndex + 1 < detailButtonCount()) {
            ++m_detailButtonIndex;
            if (m_navSfxCb) m_navSfxCb();
        }
        return true;
    }

    if (m_focusArea == FocusArea::Tabs) {
        if (currentEntryCount() > 0) {
            m_focusArea = FocusArea::Content;
            m_contentFocusArea = ContentFocusArea::Grid;
            ensureSelectionVisible();
            if (m_navSfxCb) m_navSfxCb();
            logTransition("RIGHT");
            return true;
        }
        if (headerButtonCount() > 0) {
            m_focusArea = FocusArea::Content;
            m_contentFocusArea = ContentFocusArea::Header;
            if (isIconTab()) {
                int firstAvail = 0;
                while (firstAvail < headerButtonCount() && !isHeaderActionAvailable(headerActionAt(firstAvail))) {
                    ++firstAvail;
                }
                m_headerButtonIndex = std::min(headerButtonCount() - 1, firstAvail);
            } else {
                m_headerButtonIndex = defaultHeaderIndex();
            }
            if (m_navSfxCb) m_navSfxCb();
            logTransition("RIGHT");
            return true;
        }
        return false;
    }

    if (m_contentFocusArea == ContentFocusArea::Header) {
        if (isIconTab()) {
            int next = m_headerButtonIndex + 1;
            while (next < headerButtonCount() && !isHeaderActionAvailable(headerActionAt(next))) {
                ++next;
            }
            if (next < headerButtonCount()) {
                m_headerButtonIndex = next;
                if (m_navSfxCb) m_navSfxCb();
            }
        } else if (isMusicTab()) {
            // Along the filters and transport buttons; past the last one, up to Search.
            const int search = musicHeaderIndexOf(HeaderAction::Search);
            if (headerActionAt(m_headerButtonIndex) == HeaderAction::Search) {
                // already at the far end
            } else if (m_headerButtonIndex + 1 < search) {
                ++m_headerButtonIndex;
                if (m_navSfxCb) m_navSfxCb();
            } else if (search >= 0) {
                m_headerButtonIndex = search;
                if (m_navSfxCb) m_navSfxCb();
            }
        } else {
            if (m_headerButtonIndex + 1 < headerButtonCount()) {
                ++m_headerButtonIndex;
            } else if (currentEntryCount() > 0) {
                m_contentFocusArea = ContentFocusArea::Grid;
            }
            if (m_navSfxCb) m_navSfxCb();
        }
        logTransition("RIGHT");
        return true;
    }

    if (m_contentFocusArea == ContentFocusArea::Pager) {
        if (m_pageButtonIndex < 1)
            ++m_pageButtonIndex;
        if (m_navSfxCb) m_navSfxCb();
        logTransition("RIGHT");
        return true;
    }

    int count = currentEntryCount();
    if (count <= 0) {
        logTransition("RIGHT");
        return true;
    }

    int selected = std::max(0, currentSelectedIndex());
    if (selected + 1 < count && selected % kGridCols < kGridCols - 1) {
        setCurrentSelectedIndex(selected + 1);
        if (m_navSfxCb) m_navSfxCb();
    }
    logTransition("RIGHT");
    return true;
}

int ThemeShopScreen::hitTestGridCard(const nxui::Rect& content, float x, float y) const {
    GridLayout layout = makeGridLayout(content, hasBannerArea(), isMusicTab(), bannerVisible());
    int count = currentEntryCount();
    if (count <= 0 || !layout.grid.contains(x, y))
        return -1;

    int start = currentScrollRow() * kGridCols;
    int end = std::min(count, start + kGridCols * kVisibleRows);
    for (int i = start; i < end; ++i) {
        int local = i - start;
        if (gridCardRect(layout, local).contains(x, y))
            return i;
    }

    return -1;
}

bool ThemeShopScreen::handleCustomTouch(nxui::Input& input, const nxui::Rect&, const nxui::Rect& tabs, const nxui::Rect& content) {
    // The header button under the finger, as an index into headerActions().
    auto headerHit = [&](float x, float y) {
        const auto actions = headerActions();
        GridLayout layout = makeGridLayout(content, hasBannerArea(), isMusicTab(), bannerVisible());
        for (int i = 0; i < (int)actions.size(); ++i)
            if (headerActionRect(layout, (int)actions[(size_t)i]).contains(x, y))
                return i;
        return -1;
    };
    auto pagePrevHit = [&](float x, float y) {
        return pageCount() > 1 && makeGridLayout(content, hasBannerArea(), isMusicTab(), bannerVisible()).pagePrevButton.contains(x, y);
    };
    auto pageNextHit = [&](float x, float y) {
        return pageCount() > 1 && makeGridLayout(content, hasBannerArea(), isMusicTab(), bannerVisible()).pageNextButton.contains(x, y);
    };
    auto detailPreviewHitIndex = [&](float x, float y) {
        if (!isCommunityTab() || !m_detailOpen)
            return -1;

        DetailPreviewControls controls = detailPreviewControls(detailPreviewRect(detailDialogRect(content)));
        nxui::Rect previewRect = detailPreviewRect(detailDialogRect(content));
        auto rects = detailPreviewControlRects(controls, previewRect, detailScreenshotCount());
        for (int i = 0; i < (int)rects.size(); ++i) {
            if (rects[(size_t)i].contains(x, y))
                return i;
        }
        return -1;
    };
    auto fullscreenHitIndex = [&](float x, float y) {
        FullscreenOverlayLayout overlay = makeFullscreenOverlayLayout(content);
        if (detailScreenshotCount() > 1 && overlay.prev.contains(x, y))
            return 0;
        if (detailScreenshotCount() > 1 && overlay.next.contains(x, y))
            return 1;
        if (overlay.close.contains(x, y) || overlay.preview.contains(x, y) || content.contains(x, y))
            return 2;
        return -1;
    };

    if (input.touchDown()) {
        float x = input.touchX();
        float y = input.touchY();
        m_themeTouchTarget = ThemeTouchTarget::None;
        m_themeTouchIndex = -1;
        m_themeTouchStartX = x;
        m_themeTouchStartY = y;

        if (tabs.contains(x, y))
            return false;
        if (!content.contains(x, y) && !m_detailOpen)
            return false;

        if (m_detailOpen) {
            if (m_detailFullscreen) {
                m_themeTouchTarget = ThemeTouchTarget::FullscreenPreview;
                m_themeTouchIndex = fullscreenHitIndex(x, y);
                return true;
            }

            nxui::Rect dialog = detailDialogRect(content);
            if (!dialog.contains(x, y)) {
                m_themeTouchTarget = ThemeTouchTarget::DetailBackdrop;
                return true;
            }

            int previewHit = detailPreviewHitIndex(x, y);
            if (previewHit >= 0) {
                m_themeTouchTarget = ThemeTouchTarget::DetailPreviewControl;
                m_themeTouchIndex = previewHit;
                return true;
            }

            auto buttons = detailButtonRects(dialog, detailButtonCount());
            for (int i = 0; i < (int)buttons.size(); ++i) {
                if (buttons[(size_t)i].contains(x, y)) {
                    m_themeTouchTarget = ThemeTouchTarget::DetailButton;
                    m_themeTouchIndex = i;
                    return true;
                }
            }

            return true;
        }

        if (const int h = headerHit(x, y); h >= 0) {
            m_themeTouchTarget = ThemeTouchTarget::Search;
            m_themeTouchIndex = h;
            m_musicTouchHeader = isMusicTab() ? (int)headerActionAt(h) : -1;
            return true;
        }

        if (pagePrevHit(x, y)) {
            m_themeTouchTarget = ThemeTouchTarget::PagePrev;
            return true;
        }

        if (pageNextHit(x, y)) {
            m_themeTouchTarget = ThemeTouchTarget::PageNext;
            return true;
        }

        int hit = hitTestGridCard(content, x, y);
        if (hit >= 0) {
            m_themeTouchTarget = ThemeTouchTarget::GridCard;
            if (isMusicTab()) {
                YouTubeClient::TrackItem touched;
                m_musicTouchId = m_youTubeClient.getTrack((size_t)hit, touched) ? touched.id : std::string();
                GridLayout musicLayout = makeGridLayout(content, hasBannerArea(), true, bannerVisible());
                const int local = hit - currentScrollRow() * kGridCols;
                if (musicCardActionRect(gridCardRect(musicLayout, local)).expanded(6.f).contains(x, y))
                    m_themeTouchTarget = ThemeTouchTarget::MusicCardAction;
            }
            m_themeTouchIndex = hit;
            return true;
        }

        return content.contains(x, y);
    }

    if (input.isTouching() && m_themeTouchTarget != ThemeTouchTarget::None) {
        float dx = std::abs(input.touchX() - m_themeTouchStartX);
        float dy = std::abs(input.touchY() - m_themeTouchStartY);
        if (dx > 18.f || dy > 18.f) {
            m_themeTouchTarget = ThemeTouchTarget::None;
            m_themeTouchIndex = -1;
        }
        return true;
    }

    if (input.touchUp()) {
        float x = input.touchX();
        float y = input.touchY();
        ThemeTouchTarget target = m_themeTouchTarget;
        int hitIndex = m_themeTouchIndex;
        m_themeTouchTarget = ThemeTouchTarget::None;
        m_themeTouchIndex = -1;

        if (target == ThemeTouchTarget::None)
            return content.contains(x, y);

        switch (target) {
            case ThemeTouchTarget::Search: // any header button
                // The Music header changes while it is open (the player strip
                // comes and goes): the same button, not the same position.
                if (hitIndex >= 0 && headerHit(x, y) == hitIndex
                    && (!isMusicTab() || m_musicTouchHeader == (int)headerActionAt(hitIndex))) {
                    m_headerButtonIndex = hitIndex;
                    runHeaderAction(headerActionAt(hitIndex));
                    if (m_activateSfxCb) m_activateSfxCb();
                }
                return true;
            case ThemeTouchTarget::Refresh:
                return true;
            case ThemeTouchTarget::PagePrev:
                if (pagePrevHit(x, y)) {
                    m_contentFocusArea = ContentFocusArea::Pager;
                    m_pageButtonIndex = 0;
                    int before = currentPage();
                    stepPage(-1);
                    if (before != currentPage() && m_navSfxCb) m_navSfxCb();
                }
                return true;
            case ThemeTouchTarget::PageNext:
                if (pageNextHit(x, y)) {
                    m_contentFocusArea = ContentFocusArea::Pager;
                    m_pageButtonIndex = 1;
                    int before = currentPage();
                    stepPage(1);
                    if (before != currentPage() && m_navSfxCb) m_navSfxCb();
                }
                return true;
            case ThemeTouchTarget::GridCard:
                if (hitTestGridCard(content, x, y) == hitIndex && (!isMusicTab() || musicTouchStillValid(hitIndex))) {
                    bool alreadyFocused = (m_focusArea == FocusArea::Content
                        && m_contentFocusArea == ContentFocusArea::Grid
                        && currentSelectedIndex() == hitIndex);
                    setCurrentSelectedIndex(hitIndex);
                    m_focusArea = FocusArea::Content;
                    m_contentFocusArea = ContentFocusArea::Grid;
                    ensureSelectionVisible();
                    if (alreadyFocused) {
                        openDetail();
                        if (m_activateSfxCb) m_activateSfxCb();
                    } else if (m_navSfxCb) {
                        m_navSfxCb();
                    }
                }
                return true;
            case ThemeTouchTarget::MusicCardAction:
                if (hitTestGridCard(content, x, y) == hitIndex && musicTouchStillValid(hitIndex)) {
                    setCurrentSelectedIndex(hitIndex);
                    m_focusArea = FocusArea::Content;
                    m_contentFocusArea = ContentFocusArea::Grid;
                    ensureSelectionVisible();
                    YouTubeClient::TrackItem track;
                    if (selectedMusicTrack(track))
                        activateMusicPrimary(track);
                    if (m_activateSfxCb) m_activateSfxCb();
                }
                return true;
            case ThemeTouchTarget::DetailPreviewControl:
                if (hitIndex == detailPreviewHitIndex(x, y)) {
                    if (hitIndex == 0) {
                        if (detailScreenshotCount() > 1) {
                            int before = m_detailScreenshotIndex;
                            stepDetailScreenshot(-1);
                            if (before != m_detailScreenshotIndex && m_navSfxCb) m_navSfxCb();
                        }
                    } else if ((hitIndex == 1 && detailScreenshotCount() > 1)
                            || (hitIndex == 0 && detailScreenshotCount() == 1)) {
                        m_detailFocusArea = DetailFocusArea::Preview;
                        m_detailFullscreen = true;
                        m_detailFullscreenAnim.set(1.f, 0.18f, nxui::Easing::outCubic);
                        if (m_activateSfxCb) m_activateSfxCb();
                    } else if (hitIndex == 2 && detailScreenshotCount() > 1) {
                        int before = m_detailScreenshotIndex;
                        stepDetailScreenshot(1);
                        if (before != m_detailScreenshotIndex && m_navSfxCb) m_navSfxCb();
                    }
                }
                return true;
            case ThemeTouchTarget::DetailButton: {
                nxui::Rect dialog = detailDialogRect(content);
                auto buttons = detailButtonRects(dialog, detailButtonCount());
                if (hitIndex >= 0 && hitIndex < (int)buttons.size() && buttons[(size_t)hitIndex].contains(x, y)) {
                    m_detailButtonIndex = hitIndex;
                    activateDetailButton(hitIndex);
                    if (m_activateSfxCb) m_activateSfxCb();
                }
                return true;
            }
            case ThemeTouchTarget::FullscreenPreview:
                if (hitIndex == fullscreenHitIndex(x, y)) {
                    if (hitIndex == 0) {
                        int before = m_detailScreenshotIndex;
                        stepDetailScreenshot(-1);
                        if (before != m_detailScreenshotIndex && m_navSfxCb) m_navSfxCb();
                    } else if (hitIndex == 1) {
                        int before = m_detailScreenshotIndex;
                        stepDetailScreenshot(1);
                        if (before != m_detailScreenshotIndex && m_navSfxCb) m_navSfxCb();
                    } else if (hitIndex == 2) {
                        m_detailFullscreen = false;
                        m_detailFullscreenAnim.set(0.f, 0.16f, nxui::Easing::outQuad);
                        if (m_closeSfxCb) m_closeSfxCb();
                    }
                }
                return true;
            case ThemeTouchTarget::DetailBackdrop:
                if (!detailDialogRect(content).contains(x, y)) {
                    closeDetail();
                    if (m_closeSfxCb) m_closeSfxCb();
                }
                return true;
            case ThemeTouchTarget::None:
                return false;
        }
    }

    return false;
}

void ThemeShopScreen::drawCustomContent(nxui::Renderer& ren, const nxui::Rect&, const nxui::Rect& content, float opacity) {
    auto& i18n = nxui::I18n::instance();
    GridLayout layout = makeGridLayout(content, hasBannerArea(), isMusicTab(), bannerVisible());
    float slideT = std::clamp(m_contentSlideAnim.value(), 0.f, 1.f);
    float slideOffset = (1.f - slideT) * 24.f * (float)m_tabSwitchDir;
    float contentOpacity = opacity * slideT;
    int count = currentEntryCount();

    if (m_renderDiagnosticsActive) {
        const ThemeShopEntry* installed = selectedThemeShopEntry();
        const ThemeCatalogClient::Entry* community = selectedCommunityThemeEntry();
        DebugLog::log("[themeshop-render] tab=%d count=%d installedCount=%zu communityCount=%zu selectedInstalled=%s selectedCommunity=%s detail=%d fullscreen=%d focusArea=%d contentFocus=%d active=%d visible=%d opacity=%.2f contentOpacity=%.2f",
                      m_tabIndex,
                      count,
                      m_themeShopEntries.size(),
                      m_communityEntries.size(),
                      installed ? installed->id.c_str() : "<none>",
                      community ? community->id.c_str() : "<none>",
                      m_detailOpen ? 1 : 0,
                      m_detailFullscreen ? 1 : 0,
                      (int)m_focusArea,
                      (int)m_contentFocusArea,
                      isActive() ? 1 : 0,
                      isVisible() ? 1 : 0,
                      opacity,
                      contentOpacity);
    }

    layout.header.y += slideOffset;
    layout.refreshButton.y += slideOffset;
    layout.searchButton.y += slideOffset;
    layout.filtersRow.y += slideOffset;
    layout.banner.y += slideOffset;
    layout.pagePrevButton.y += slideOffset;
    layout.pageCounter.y += slideOffset;
    layout.pageNextButton.y += slideOffset;
    layout.grid.y += slideOffset;

    std::string title, subtitle;
    if (isMusicTab()) {
        title = i18n.tr("themeshop.tabs.music", "Músicas (YouTube)");
        subtitle = i18n.tr("themeshop.music.subtitle", "Your song library and search results.");
    } else if (isThemesTab()) {
        title = i18n.tr("themeshop.themes.title", "Temas");
        subtitle = i18n.tr("themeshop.themes.subtitle", "Personalize a aparência do seu OmniLaunch");
    } else if (isIconTab()) {
        title = i18n.tr("themeshop.icons.title", "Ícones");
        subtitle = i18n.tr("themeshop.icons.subtitle", "Pacotes de ícones para o menu, aplicados na hora.");
    } else {
        title = i18n.tr("themeshop.installed.title", "Installed Theme Library");
        subtitle = i18n.tr("themeshop.installed.subtitle", "Your local themes in a gallery layout.");
    }

    float titleScale = !layout.hasBanner ? 1.15f : (isMusicTab() ? 1.12f : 1.00f);
    float subScale = !layout.hasBanner ? 0.76f : 0.72f;
    float subOffsetY = !layout.hasBanner ? 40.f : (isMusicTab() ? 36.f : 32.f);
    // The Music title sits after its note icon.
    float titleX = layout.header.x;
    if (isMusicTab()) {
        const nxui::Rect icon = {layout.header.x, layout.header.y + 4.f, 44.f, 44.f};
        drawMusicNoteIcon(ren, icon, m_theme->cursorNormal.withAlpha(contentOpacity));
        titleX = icon.right() + 12.f;
    }

    ren.drawText(title, {titleX, layout.header.y + (!layout.hasBanner ? 0.f : 2.f)}, m_font,
                 m_theme->textPrimary.withAlpha(contentOpacity), titleScale);
    const float titleWidth = std::max(0.f, (isCommunityTab() ? layout.refreshButton.x : layout.searchButton.x) - titleX - 20.f);
    ren.drawText(ellipsize(m_smallFont, subtitle, titleWidth, subScale),
                 {titleX, layout.header.y + subOffsetY}, m_smallFont,
                 m_theme->textSecondary.withAlpha(0.90f * contentOpacity), subScale);

    std::string searchLabel = isMusicTab()
        ? (!m_youtubeSearchQuery.empty() ? m_youtubeSearchQuery : i18n.tr("themeshop.music.search_button", "Search songs..."))
        : (!m_searchQuery.empty() ? m_searchQuery : i18n.tr("themeshop.search.button", "Buscar"));
    const bool headerFocused = !m_detailOpen && m_focusArea == FocusArea::Content
        && m_contentFocusArea == ContentFocusArea::Header;
    const auto actions = headerActions();
    auto actionFocused = [&](HeaderAction a) {
        return headerFocused && headerActionAt(m_headerButtonIndex) == a;
    };
    bool searchSelected = actionFocused(HeaderAction::Search);
    std::vector<int> actionCodes;
    for (auto a : actions) actionCodes.push_back((int)a);

    // Themes tab: animated / static segmented control and totals
    if (isThemesTab() || m_tabIndex == 0) {
        const std::string labels[2] = {
            "▶ " + i18n.tr("themeshop.themes.animated", "Animados"),
            "▧ " + i18n.tr("themeshop.themes.static", "Estáticos"),
        };
        for (int s = 0; s < 2; ++s) {
            const nxui::Rect r = headerActionRect(layout, s);
            const bool on = (s == 0) == (isThemesTab() ? m_themeCatalogAnimated : m_installedThemeAnimated);
            const bool focus = actionFocused(s == 0 ? HeaderAction::ShowAnimated : HeaderAction::ShowStatic);
            nxui::Color segBg = on ? m_theme->cursorNormal.withAlpha(0.32f * contentOpacity)
                                   : m_theme->panelBase.withAlpha(0.18f * contentOpacity);
            nxui::Color segBorder = (on || focus ? m_theme->cursorNormal : m_theme->panelBorder)
                .withAlpha((focus ? 1.0f : on ? 0.65f : 0.30f) * contentOpacity);
            ren.drawRoundedRect(r, segBg, 18.f);
            ren.drawRoundedRectOutline(r, segBorder, 18.f, (focus || on) ? 2.0f : 1.0f);
            const std::string label = ellipsize(m_smallFont, labels[s], r.width - 16.f, 0.74f);
            const nxui::Vec2 ls = measureTextCached(m_smallFont, label);
            ren.drawText(label, {r.x + (r.width - ls.x * 0.74f) * 0.5f, r.y + (r.height - ls.y * 0.74f) * 0.5f},
                         m_smallFont,
                         (on ? m_theme->textPrimary : m_theme->textSecondary).withAlpha(contentOpacity), 0.74f);
        }

        // Horizontal divider extending to the right edge of ContentArea
        float lineX = layout.filtersRow.x + 374.f; // 714.f
        float lineW = std::max(0.f, content.right() - lineX);
        ren.drawRoundedRect({lineX, layout.filtersRow.y + layout.filtersRow.height * 0.5f, lineW, 1.f},
                            nxui::Color(0.208f, 0.235f, 0.298f, 0.50f * contentOpacity), 0.f);

        // Catalogue Information row below segmented control
        std::string totals = isThemesTab() ? communityCatalogueTotals() : (m_tabIndex == 0 ? installedThemeTotals() : std::string{});
        if (!totals.empty()) {
            ren.drawText(totals, {layout.header.x, layout.filtersRow.bottom() + 9.f}, m_smallFont,
                         (m_theme ? m_theme->textSecondary : nxui::Color(0.522f, 0.561f, 0.647f)).withAlpha(0.85f * contentOpacity), 0.72f);
        }
    } else if (isIconTab()) {
        const std::string labels[] = {
            i18n.tr("iconstore.sort_popular", "Most popular"),
            i18n.tr("iconstore.sort_recent", "Recently updated"),
            i18n.tr("iconstore.sort_new", "Newest"),
            i18n.tr("iconstore.sort_all", "All"),
        };
        for (int i = 0; i < 4; ++i) {
            const auto action = static_cast<HeaderAction>((int)HeaderAction::IconPopular + i);
            const bool focused = actionFocused(action);
            const bool available = isHeaderActionAvailable(action);
            const bool activeSort = (i == m_iconsFilterIndex);
            nxui::Color textColor = available
                ? (activeSort ? (m_theme ? m_theme->cursorNormal : nxui::Color(0.086f, 0.851f, 1.0f)) : (m_theme ? m_theme->textPrimary : nxui::Color::white()))
                : (m_theme ? m_theme->textSecondary.withAlpha(0.38f) : nxui::Color(0.522f, 0.561f, 0.647f, 0.38f));
            const nxui::Rect btnRect = headerActionRect(layout, (int)action);
            drawActionButtonChip(ren, m_smallFont, btnRect, labels[i],
                                 m_theme, textColor, contentOpacity,
                                 focused ? 1.f : 0.f, activeSort ? 0.85f : 0.f, 0.72f);
            if (focused && available) {
                auto style = switchu::ui::resolveActionButtonStyle(m_theme, contentOpacity, 1.f, activeSort ? 0.85f : 0.f);
                nxui::Rect scaledRect = switchu::ui::scaledActionButtonRect(btnRect, style.scale);
                float radius = std::min(kActionButtonRadius, scaledRect.height * 0.5f);
                nxui::Color focusColor = (m_theme ? m_theme->cursorNormal : nxui::Color(0.086f, 0.851f, 1.0f)).withAlpha(0.95f * contentOpacity);
                ren.drawRoundedRectOutline(scaledRect, focusColor, radius, 2.5f);
                ren.drawRoundedRectOutline(scaledRect.expanded(1.5f), focusColor.withAlpha(0.40f * contentOpacity), radius + 1.5f, 1.5f);
            }
        }
    } else if (isMusicTab()) {
        // Collections. The active one is not the focused one: focus is the
        // controller's cursor, active is what the grid shows.
        const YouTubeClient::Collection shown = m_youTubeClient.collection();
        struct Filter { HeaderAction action; YouTubeClient::Collection collection; std::string label; size_t count; };
        std::vector<Filter> filters;
        filters.push_back({HeaderAction::MusicLibrary, YouTubeClient::Collection::Library,
                           i18n.tr("themeshop.music.filter_library", "Library"),
                           m_youTubeClient.collectionCount(YouTubeClient::Collection::Library)});
        filters.push_back({HeaderAction::MusicResults, YouTubeClient::Collection::Results,
                           i18n.tr("themeshop.music.filter_results", "Results"),
                           m_youTubeClient.collectionCount(YouTubeClient::Collection::Results)});
        if (m_youTubeClient.recentAvailable())
            filters.push_back({HeaderAction::MusicRecent, YouTubeClient::Collection::Recent,
                               i18n.tr("themeshop.music.filter_recent", "Recent"),
                               m_youTubeClient.collectionCount(YouTubeClient::Collection::Recent)});
        for (const auto& f : filters) {
            const nxui::Rect r = headerActionRect(layout, (int)f.action);
            const bool active = f.collection == shown;
            const bool focused = actionFocused(f.action);
            const std::string text = f.label + (f.count > 0 ? " " + std::to_string(f.count) : std::string());
            drawActionButtonChip(ren, m_smallFont, r, text, m_theme,
                                 active ? m_theme->cursorNormal : m_theme->textPrimary, contentOpacity,
                                 focused ? 1.f : 0.f, active ? 0.85f : 0.f, 0.72f);
            if (focused) {
                auto style = switchu::ui::resolveActionButtonStyle(m_theme, contentOpacity, 1.f, active ? 0.85f : 0.f);
                nxui::Rect scaledRect = switchu::ui::scaledActionButtonRect(r, style.scale);
                const float radius = std::min(kActionButtonRadius, scaledRect.height * 0.5f);
                const nxui::Color focusColor = m_theme->cursorNormal.withAlpha(0.95f * contentOpacity);
                ren.drawRoundedRectOutline(scaledRect, focusColor, radius, 2.5f);
                ren.drawRoundedRectOutline(scaledRect.expanded(1.5f), focusColor.withAlpha(0.40f * contentOpacity), radius + 1.5f, 1.5f);
            }
        }

        // Compact player strip: the shared player's state, nothing of its own.
        if (m_musicPlayerVisible) {
            const nxui::Rect strip = musicPlayerRect(layout);
            const nxui::Rect prev = musicTransportRect(layout, 0);
            const nxui::Rect play = musicTransportRect(layout, 1);
            const nxui::Rect next = musicTransportRect(layout, 2);
            ren.drawRoundedRect(strip, m_theme->panelBase.withAlpha(0.30f * contentOpacity), strip.height * 0.5f);
            ren.drawRoundedRectOutline(strip, m_theme->panelBorder.withAlpha(0.45f * contentOpacity), strip.height * 0.5f, 1.f);
            struct Btn { nxui::Rect rect; HeaderAction action; TransportGlyph glyph; };
            const Btn buttons[3] = {
                {prev, HeaderAction::MusicPrev, TransportGlyph::Previous},
                {play, HeaderAction::MusicPlayPause, m_musicState.paused ? TransportGlyph::Play : TransportGlyph::Pause},
                {next, HeaderAction::MusicNext, TransportGlyph::Next},
            };
            for (const auto& b : buttons) {
                const bool focused = actionFocused(b.action);
                const nxui::Color tone = (focused ? m_theme->cursorNormal : m_theme->textPrimary).withAlpha(contentOpacity);
                if (focused) {
                    ren.drawRoundedRect(b.rect, m_theme->cursorNormal.withAlpha(0.22f * contentOpacity), b.rect.height * 0.5f);
                    ren.drawRoundedRectOutline(b.rect, m_theme->cursorNormal.withAlpha(0.95f * contentOpacity), b.rect.height * 0.5f, 2.f);
                }
                drawTransportGlyph(ren, b.glyph, b.rect.x + b.rect.width * 0.5f, b.rect.y + b.rect.height * 0.5f, 13.f, tone);
            }
            // Title, then position / duration on a thin bar.
            const float textX = next.right() + 10.f;
            const float textW = std::max(0.f, strip.right() - 12.f - textX);
            ren.drawText(ellipsize(m_smallFont, m_musicState.title, textW, 0.66f), {textX, strip.y + 2.f}, m_smallFont,
                         m_theme->textPrimary.withAlpha(contentOpacity), 0.66f);
            const double dur = m_musicState.duration;
            const double pos = dur > 0.0 ? std::min(m_musicState.position, dur) : m_musicState.position;
            const std::string clock = music::formatClock(pos) + (dur > 0.0 ? " / " + music::formatClock(dur) : std::string());
            ren.drawText(clock, {textX, strip.y + 17.f}, m_smallFont,
                         m_theme->textSecondary.withAlpha(0.90f * contentOpacity), 0.58f);
            const nxui::Rect bar = {textX, strip.bottom() - 5.f, textW, 3.f};
            ren.drawRoundedRect(bar, m_theme->panelBorder.withAlpha(0.50f * contentOpacity), 1.5f);
            if (dur > 0.0)
                ren.drawRoundedRect({bar.x, bar.y, bar.width * (float)(pos / dur), bar.height},
                                    m_theme->cursorNormal.withAlpha(contentOpacity), 1.5f);
        }
    }

    // Dynamic Carousel Banner (Icons and Music)
    if (layout.hasBanner && layout.banner.height > 10.f) {
        std::string tabKey = isMusicTab() ? "music" : "icons";
        auto banners = BannerClient::instance().getBanners(tabKey);
        if (!banners.empty()) {
            int bannerIdx = m_activeBannerIndex % (int)banners.size();
            const auto& banner = banners[(size_t)bannerIdx];
            BannerClient::instance().primeImage(banner);
            // Touch the visible entry after prefetching, so cache eviction cannot
            // destroy the texture whose raw pointer is used during this draw.
            if (banners.size() > 1)
                BannerClient::instance().primeImage(banners[(size_t)((bannerIdx + 1) % (int)banners.size())]);
            const nxui::Texture* bannerTex = BannerClient::instance().bannerTexture(banner);
            drawDynamicBanner(ren, m_font, m_smallFont, m_theme, layout.banner, banner, bannerTex,
                              m_uiTime, contentOpacity, bannerIdx, (int)banners.size());
        }
    }



    std::string searchDisplay = "🔍 " + searchLabel;
    drawActionButtonChip(ren,
                         m_smallFont,
                         layout.searchButton,
                         searchDisplay,
                         m_theme,
                         m_theme ? m_theme->textPrimary : nxui::Color::white(),
                         contentOpacity,
                         searchSelected ? 1.f : 0.f,
                         searchSelected ? 1.f : (m_searchQuery.empty() && m_youtubeSearchQuery.empty() ? 0.f : 0.72f),
                         0.76f);

    std::string counterText;
    if (isMusicTab() && m_youTubeClient.isSearching()) {
        counterText = i18n.tr("themeshop.music.searching", "Searching");
    } else if (count > 0) {
        int selected = std::max(0, currentSelectedIndex()) + 1;
        counterText = std::to_string(selected) + " / " + std::to_string(count);
    } else if (isCommunityTab() && catalogLoadState().isRunning()) {
        counterText = i18n.tr("themeshop.community.counter_loading", "Loading");
    } else {
        counterText = "0 / 0";
    }
    nxui::Vec2 countSize = measureTextCached(m_font, counterText);
    float countRight = (isCommunityTab() ? layout.refreshButton.x : layout.searchButton.x) - 18.f;
    // The Themes tab has its animated / static switch on that line; the
    // position still shows in the footer ("1-4 / 87") and the page counter.
    if (!isThemesTab() && !isMusicTab())
        ren.drawText(counterText,
                     {countRight - countSize.x * 0.90f, layout.header.y + 4.f},
                     m_font,
                     m_theme->textPrimary.withAlpha(contentOpacity),
                     0.90f);

    if (!activeTransferState().label().empty()) {
        const ThemeTransferState& transfer = activeTransferState();
        nxui::Color statusFill = m_theme->panelBase.withAlpha(0.18f);
        nxui::Color statusBorder = m_theme->panelBorder.withAlpha(0.28f);
        if (transfer.isRunning()) {
            statusFill = m_theme->cursorNormal.withAlpha(0.16f);
            statusBorder = m_theme->cursorNormal.withAlpha(0.42f);
        } else if (transfer.isReady()) {
            statusFill = nxui::Color(0.18f, 0.50f, 0.28f, 0.18f);
            statusBorder = nxui::Color(0.34f, 0.92f, 0.52f, 0.42f);
        } else if (transfer.hasFailed()) {
            statusFill = nxui::Color(0.52f, 0.18f, 0.16f, 0.20f);
            statusBorder = nxui::Color(0.98f, 0.34f, 0.30f, 0.42f);
        }

        float titleW = m_font ? measureTextCached(m_font, title).x * 1.0f : 120.f;
        float statusX = layout.header.x + titleW + 24.f;
        float rightBound = isCommunityTab() ? layout.refreshButton.x : layout.searchButton.x;
        float maxStatusW = std::max(120.f, rightBound - statusX - 14.f);
        nxui::Rect statusChip = {
            statusX,
            layout.header.y + 4.f,
            std::min(maxStatusW, 360.f),
            28.f
        };
        drawChip(ren,
                 m_smallFont,
                 statusChip,
                 transferLabel(transfer),
                 statusFill,
                 statusBorder,
                 m_theme->textPrimary,
                 contentOpacity,
                 0.70f);
        if (transfer.isRunning()) {
            drawSpinner(ren,
                        {statusChip.x + 16.f, statusChip.y + statusChip.height * 0.5f},
                        7.f,
                        m_uiTime,
                        m_theme->cursorNormal,
                        contentOpacity);
        }
    }

    if (isCommunityTab()) {
        std::string refreshLabel = catalogLoadState().isRunning()
            ? (i18n.tr("themeshop.community.refreshing", "Atualizando"))
            : (i18n.tr("themeshop.community.refresh", "Atualizar"));
        std::string refreshDisplay = catalogLoadState().isRunning() ? ("   " + refreshLabel) : ("⟳ " + refreshLabel);
        bool refreshSelected = actionFocused(HeaderAction::Refresh);
        drawActionButtonChip(ren,
                             m_smallFont,
                             layout.refreshButton,
                             refreshDisplay,
                             m_theme,
                             m_theme ? m_theme->textPrimary : nxui::Color(0.961f, 0.969f, 0.988f),
                             contentOpacity,
                             refreshSelected ? 1.f : 0.f,
                             refreshSelected ? 1.f : 0.68f,
                             0.76f);
        if (catalogLoadState().isRunning()) {
            drawSpinner(ren,
                        {layout.refreshButton.x + 18.f, layout.refreshButton.y + layout.refreshButton.height * 0.5f},
                        7.f,
                        m_uiTime,
                        m_theme ? m_theme->cursorNormal : nxui::Color(0.086f, 0.851f, 1.0f),
                        contentOpacity);
        }
    }

    const int pages = pageCount();
    const int page = currentPage();
    const bool canPagePrev = page > 0;
    const bool canPageNext = page + 1 < pages;
    const bool pagerFocused = !m_detailOpen
        && m_focusArea == FocusArea::Content
        && m_contentFocusArea == ContentFocusArea::Pager;
    drawActionButtonChip(ren,
                         m_smallFont,
                         layout.pagePrevButton,
                         "‹ " + i18n.tr("themeshop.page.prev", "Previous"),
                         m_theme,
                         canPagePrev ? (m_theme ? m_theme->textPrimary : nxui::Color::white())
                                     : (m_theme ? m_theme->textSecondary : nxui::Color(0.522f, 0.561f, 0.647f)),
                         contentOpacity,
                         pagerFocused && m_pageButtonIndex == 0 ? 1.f : 0.f,
                         canPagePrev ? (pagerFocused && m_pageButtonIndex == 0 ? 1.f : 0.18f) : 0.f,
                         0.74f);
    drawChip(ren,
             m_smallFont,
             layout.pageCounter,
             std::to_string(page + 1) + " / " + std::to_string(pages),
             m_theme ? m_theme->panelBase.withAlpha(0.70f) : nxui::Color(0.098f, 0.110f, 0.149f, 0.70f),
             m_theme ? m_theme->panelBorder.withAlpha(0.50f) : nxui::Color(0.208f, 0.227f, 0.282f, 0.50f),
             m_theme ? m_theme->textPrimary : nxui::Color::white(),
             contentOpacity,
             0.74f);
    drawActionButtonChip(ren,
                         m_smallFont,
                         layout.pageNextButton,
                         i18n.tr("themeshop.page.next", "Next") + " ›",
                         m_theme,
                         canPageNext ? (m_theme ? m_theme->textPrimary : nxui::Color::white())
                                     : (m_theme ? m_theme->textSecondary : nxui::Color(0.522f, 0.561f, 0.647f)),
                         contentOpacity,
                         pagerFocused && m_pageButtonIndex == 1 ? 1.f : 0.f,
                         canPageNext ? (pagerFocused && m_pageButtonIndex == 1 ? 1.f : 0.45f) : 0.f,
                         0.74f);

    if (pagerFocused) {
        nxui::Rect target = m_pageButtonIndex == 0 ? layout.pagePrevButton : layout.pageNextButton;
        m_focusCursor.moveTo(target.expanded(2.f), 20.f, 0.08f);
    }

    if (isCommunityTab() && catalogLoadState().isRunning() && count == 0) {
        nxui::Vec2 center = {layout.grid.x + layout.grid.width * 0.5f, layout.grid.y + layout.grid.height * 0.42f};
        drawSpinner(ren, center, 22.f, m_uiTime, m_theme->cursorNormal, contentOpacity);
        std::string loadingLabel = isIconTab()
            ? i18n.tr("iconstore.loading", "Loading icon packs...")
            : i18n.tr("themeshop.community.loading", "Loading theme catalog...");
        nxui::Vec2 size = measureTextCached(m_font, loadingLabel);
        ren.drawText(loadingLabel,
                     {center.x - size.x * 0.5f * 0.88f, center.y + 28.f},
                     m_font,
                     m_theme->textPrimary.withAlpha(contentOpacity),
                     0.88f);
        return;
    }

    // A new YouTube search replaces the previous results with the loading
    // panel at once: the old cards stayed up with only "Searching" beside the
    // search box, and it looked frozen.
    // Only the Results wait for a search: the Library stays usable meanwhile.
    const bool musicSearching = isMusicTab() && m_youTubeClient.isSearching()
        && m_youTubeClient.collection() == YouTubeClient::Collection::Results;
    if (count == 0 || musicSearching) {
        nxui::Rect emptyBox = {
            layout.grid.x + layout.grid.width * 0.14f,
            layout.grid.y + layout.grid.height * 0.22f,
            layout.grid.width * 0.72f,
            170.f
        };
        ren.drawRoundedRect(emptyBox, m_theme->panelBase.withAlpha(0.16f * contentOpacity), 20.f);
        ren.drawRoundedRectOutline(emptyBox, m_theme->panelBorder.withAlpha(0.24f * contentOpacity), 20.f, 1.2f);
        std::string emptyTitle, emptySubtitle;
        if (isMusicTab()) {
            if (musicSearching) {
                emptyTitle = i18n.tr("themeshop.music.searching_title", "Searching YouTube...");
                if (!m_youtubeSearchQuery.empty()) {
                    emptySubtitle = i18n.tr("themeshop.music.searching_for", "Looking for \"{query}\". Results appear here in a few seconds.");
                    const std::string key = "{query}";
                    const std::size_t at = emptySubtitle.find(key);
                    if (at != std::string::npos)
                        emptySubtitle.replace(at, key.size(), m_youtubeSearchQuery);
                    emptySubtitle = ellipsize(m_smallFont, emptySubtitle, emptyBox.width - 40.f, 0.76f);
                } else {
                    emptySubtitle = i18n.tr("themeshop.music.searching_hint", "Connecting to YouTube and fetching soundtracks...");
                }
            } else if (m_youTubeClient.collection() == YouTubeClient::Collection::Results) {
                const std::string failure = m_youTubeClient.lastSearchError();
                if (!failure.empty()) {
                    emptyTitle = i18n.tr("themeshop.music.search_failed", "The search could not be completed.");
                    emptySubtitle = ellipsize(m_smallFont, failure, emptyBox.width - 40.f, 0.76f);
                } else if (!m_youtubeSearchQuery.empty()) {
                    emptyTitle = i18n.tr("themeshop.music.no_results", "No songs found for this search.");
                    emptySubtitle = i18n.tr("themeshop.music.no_results_hint", "Press Search (or X) to try different keywords.");
                } else {
                    emptyTitle = i18n.tr("themeshop.music.results_empty_title", "Search YouTube");
                    emptySubtitle = i18n.tr("themeshop.music.results_empty_hint", "Press Search (or X) to find songs. They show up here.");
                }
            } else {
                emptyTitle = i18n.tr("themeshop.music.empty_installed_title", "No Local Songs Found");
                emptySubtitle = i18n.tr("themeshop.music.empty_installed_hint", "Press Search (or X) to find and download songs from YouTube.");
            }
        } else {
            bool searchActive = !m_searchQuery.empty();
            if (isIconTab()) {
                emptyTitle = searchActive
                    ? i18n.tr("iconstore.search.no_results", "No icon packs match this search.")
                    : i18n.tr("iconstore.catalog_empty", "No icon packs found.");
                emptySubtitle = searchActive
                    ? i18n.tr("themeshop.search.no_results_hint", "Press X or use Search to change or clear the filter.")
                    : (catalogLoadState().hasFailed()
                        ? i18n.tr("iconstore.catalog_failed", "The icon catalog could not be fetched. Use Refresh to try again.")
                        : i18n.tr("iconstore.empty_hint", "Add icon packs to the repository and they will appear here."));
            } else {
                emptyTitle = searchActive
                    ? i18n.tr("themeshop.search.no_results", "No themes match this search.")
                    : (isCommunityTab()
                        ? i18n.tr("themeshop.community.catalog_empty", "No published themes are listed in the catalog.")
                        : i18n.tr("themeshop.installed.empty", "No installed themes found."));
                emptySubtitle = searchActive
                    ? i18n.tr("themeshop.search.no_results_hint", "Press X or use Search to change or clear the filter.")
                    : (isCommunityTab() && catalogLoadState().hasFailed()
                        ? i18n.tr("themeshop.community.catalog_failed", "The catalog could not be fetched. Use Refresh to try again.")
                        : i18n.tr("themeshop.community.empty_hint", "Add themes to the repository and they will appear here."));
            }
        }

        nxui::Vec2 titleSize = measureTextCached(m_font, emptyTitle);
        ren.drawText(emptyTitle,
                     {emptyBox.x + (emptyBox.width - titleSize.x * 0.90f) * 0.5f, emptyBox.y + 40.f},
                     m_font,
                     m_theme->textPrimary.withAlpha(contentOpacity),
                     0.90f);
        nxui::Vec2 subSize = measureTextCached(m_smallFont, emptySubtitle);
        ren.drawText(emptySubtitle,
                     {emptyBox.x + (emptyBox.width - subSize.x * 0.76f) * 0.5f, emptyBox.y + 94.f},
                     m_smallFont,
                     m_theme->textSecondary.withAlpha(0.90f * contentOpacity),
                     0.76f);
        if (musicSearching) {
            drawSpinner(ren,
                        {emptyBox.x + emptyBox.width * 0.5f, emptyBox.y + 138.f},
                        14.f,
                        m_uiTime,
                        m_theme->cursorNormal,
                        contentOpacity);
        }
        if (!m_detailOpen && m_focusArea == FocusArea::Content && m_contentFocusArea == ContentFocusArea::Header) {
            auto headerButtons = headerButtonRects(layout, actionCodes);
            if (!headerButtons.empty()) {
                int headerIndex = std::clamp(m_headerButtonIndex, 0, (int)headerButtons.size() - 1);
                m_focusCursor.moveTo(headerButtons[(size_t)headerIndex].expanded(2.f), 20.f, 0.08f);
            }
        }
        return;
    }

    int scrollRow = currentScrollRowRef();
    int start = scrollRow * kGridCols;
    int end = std::min(count, start + kGridCols * kVisibleRows);
    int selected = std::max(0, currentSelectedIndex());
    float reveal = std::clamp(m_tabReveal.value(), 0.f, 1.f);

    for (int globalIndex = start; globalIndex < end; ++globalIndex) {
        int localIndex = globalIndex - start;
        nxui::Rect card = gridCardRect(layout, localIndex);
        float delay = std::min(0.42f, localIndex * 0.03f);
        float localReveal = std::clamp((reveal - delay) / 0.30f, 0.f, 1.f);
        float rowOpacity = contentOpacity * localReveal;
        float rise = (1.f - localReveal) * 14.f;
        card.y += rise;

        bool cardSelected = (globalIndex == selected);
        std::string titleText;
        std::string subtitleText;
        // Drawn at the right end of the author's line rather than appended to
        // it: the author is what gets ellipsized when the card is narrow, and
        // the size must not be the half that disappears.
        std::string sizeText;
        std::string versionText;
        const nxui::Texture* previewTexture = nullptr;
        PreviewPhase previewPhase = PreviewPhase::Failed;
        bool previewRequested = false;
        bool builtInDefaultPreview = false;
        bool builtInLightPreview = false;
        bool activeTheme = false;
        bool installedHere = false;
        bool updateHere = false; // icon pack with a newer archive on the server
        int sheetCols = 0, sheetRows = 0;
        float sheetFps = 10.f;

        if (isMusicTab()) {
            YouTubeClient::TrackItem track;
            if (m_youTubeClient.getTrack(static_cast<size_t>(globalIndex), track)) {
                titleText = track.title;
                subtitleText = track.author;
                versionText = track.duration;
                installedHere = track.isDownloaded;
                if (!track.thumbnailUrl.empty()) {
                    previewTexture = m_youTubeClient.thumbnailTexture(track.id);
                    auto phase = m_youTubeClient.thumbnailPhase(track.id);
                    previewPhase = (phase == YouTubeClient::PreviewPhase::Ready) ? PreviewPhase::Ready :
                                   (phase == YouTubeClient::PreviewPhase::Downloaded || phase == YouTubeClient::PreviewPhase::Loading) ? PreviewPhase::Loading :
                                   PreviewPhase::Idle;
                    if (previewPhase == PreviewPhase::Idle) {
                        m_youTubeClient.primeThumbnail(track.id, track.thumbnailUrl);
                        previewPhase = PreviewPhase::Loading;
                    }
                    previewRequested = true;
                } else {
                    previewRequested = false;
                    previewPhase = PreviewPhase::Idle;
                }
            }
        } else if (isCommunityTab()) {
            const auto& entry = m_communityEntries[(size_t)globalIndex];
            titleText = entry.name;
            subtitleText = entry.author.empty() ? i18n.tr("themeshop.community.author_unknown", "Unknown") : entry.author;
            sizeText = formatBytes(entry.packageBytes);
            versionText = entry.version;
            previewTexture = communityPreviewTexture(entry);
            previewPhase = communityPreviewPhase(entry);
            previewRequested = !entry.cover.empty() || !entry.thumbSheet.empty();
            sheetCols = entry.thumbCols;
            sheetRows = entry.thumbRows;
            sheetFps  = entry.thumbFps;
            // Marca o que já está no console, para não ser preciso abrir cada
            // tema só para descobrir que ele já foi baixado.
            if (isIconTab()) {
                const auto* pack = installedIconPack(entry.id);
                installedHere = pack != nullptr && !entry.builtin;
                activeTheme = iconPackActive(entry);
                if (pack)
                    sizeText = formatBytes(pack->bytes);
                if (entry.builtin)
                    sizeText = i18n.tr("iconstore.builtin", "Built-in");
                updateHere = iconPackHasUpdate(entry);
                if (activeTheme || updateHere)
                    installedHere = false; // the Active / Update chip takes its place
            } else {
                installedHere = installedEntryForCatalogue(entry.id) != nullptr;
            }
        } else {
            const auto& entry = m_themeShopEntries[(size_t)globalIndex];
            titleText = entry.name;
            std::string author = entry.author.empty()
                ? i18n.tr("themeshop.community.author_unknown", "Unknown")
                : entry.author;
            subtitleText = entry.source.empty() ? author : (author + " - " + entry.source);
            sizeText = formatBytes(installedThemeBytes(entry.installPath));
            versionText = entry.version;
            activeTheme = entry.active;
            previewRequested = !entry.coverPath.empty();
            builtInDefaultPreview = entry.id == "builtin:Default Dark" || entry.id == "builtin:Default Light";
            builtInLightPreview = entry.id == "builtin:Default Light";
            if (previewRequested) {
                primeInstalledPreview(entry.coverPath);
                previewTexture = installedPreviewTexture(entry.coverPath);
                previewPhase = installedPreviewPhase(entry.coverPath);
            }
        }

        bool previewLoading = previewPhase == PreviewPhase::Loading || previewPhase == PreviewPhase::Downloaded;
        std::string previewLabel = previewRequested
            ? (previewLoading
                ? i18n.tr("themeshop.preview.loading", "Loading screenshot...")
                : i18n.tr("themeshop.preview.unavailable", "Screenshot unavailable"))
            : i18n.tr("themeshop.preview.missing", "No screenshot");

        const bool isGridFocused = !m_detailOpen && m_focusArea == FocusArea::Content && m_contentFocusArea == ContentFocusArea::Grid;
        const bool showSelected = cardSelected && isGridFocused;

        if (isMusicTab()) {
            YouTubeClient::TrackItem track;
            m_youTubeClient.getTrack(static_cast<size_t>(globalIndex), track);
            const auto caps = music::capabilitiesFor(track);
            const bool isCurrent = m_musicState.active && !track.localFilePath.empty()
                && m_musicState.path == track.localFilePath;
            const bool playingNow = isCurrent && !m_musicState.paused;

            nxui::Color cardFill = m_theme->panelBase.withAlpha((showSelected ? 0.40f : 0.14f) * rowOpacity);
            nxui::Color cardBorder = showSelected
                ? m_theme->cursorNormal.withAlpha(0.95f * rowOpacity)
                : (isCurrent ? m_theme->cursorNormal.withAlpha(0.55f * rowOpacity)
                             : m_theme->panelBorder.withAlpha(0.24f * rowOpacity));
            ren.drawRoundedRect(card, cardFill, 20.f);
            if (showSelected) {
                nxui::Color glow = m_theme->cursorNormal.withAlpha(0.95f * rowOpacity);
                ren.drawRoundedRectOutline(card, glow, 20.f, 2.5f);
                ren.drawRoundedRectOutline(card.expanded(1.5f), glow.withAlpha(0.40f * rowOpacity), 21.5f, 1.5f);
                ren.drawRoundedRectOutline(card.expanded(3.0f), glow.withAlpha(0.18f * rowOpacity), 23.0f, 1.5f);
            } else {
                ren.drawRoundedRectOutline(card, cardBorder, 20.f, isCurrent ? 1.8f : 1.0f);
            }

            // Thumbnail: 16:9, cover-cropped, sized from the card.
            const float thumbH = std::min(card.height - 24.f, 96.f);
            const float thumbW = std::min(thumbH * (16.f / 9.f), card.width * 0.38f);
            const nxui::Rect thumbRect = {card.x + 12.f, card.y + (card.height - thumbH) * 0.5f, thumbW, thumbH};
            ren.drawRoundedRect(thumbRect, m_theme->panelBase.withAlpha(0.30f * rowOpacity), 12.f);
            if (previewTexture && previewTexture->valid()) {
                const nxui::Rect full{0.f, 0.f, (float)previewTexture->width(), (float)previewTexture->height()};
                ren.drawTextureRoundedSub(previewTexture, calculateCoverSource(full, thumbRect), thumbRect, 12.f,
                                          nxui::Color::white().withAlpha(rowOpacity));
            } else {
                drawPreviewPlaceholder(ren, m_smallFont, m_theme, thumbRect,
                                       previewRequested ? previewLabel : std::string(),
                                       previewLoading, m_uiTime, rowOpacity);
            }
            ren.drawRoundedRectOutline(thumbRect, m_theme->panelBorder.withAlpha(0.30f * rowOpacity), 12.f, 1.f);

            // Duration badge, bottom-right of the thumbnail: only a real duration.
            if (music::durationSeconds(track.duration) > 0) {
                const float durW = measureTextCached(m_smallFont, track.duration).x * 0.66f + 14.f;
                const nxui::Rect durChip = {thumbRect.right() - durW - 6.f, thumbRect.bottom() - 24.f, durW, 20.f};
                ren.drawRoundedRect(durChip, nxui::Color(0.f, 0.f, 0.f, 0.68f * rowOpacity), 6.f);
                const nxui::Vec2 ds = measureTextCached(m_smallFont, track.duration);
                ren.drawText(track.duration,
                             {durChip.x + (durChip.width - ds.x * 0.66f) * 0.5f,
                              durChip.y + (durChip.height - ds.y * 0.66f) * 0.5f},
                             m_smallFont, nxui::Color::white().withAlpha(rowOpacity), 0.66f);
            }

            // "Playing" badge on the thumbnail: what the player is doing, not what is selected.
            if (isCurrent) {
                const std::string badge = playingNow ? i18n.tr("themeshop.music.now_playing", "Playing")
                                                     : i18n.tr("themeshop.music.paused", "Paused");
                const float bw = measureTextCached(m_smallFont, badge).x * 0.62f + 16.f;
                const nxui::Rect chip = {thumbRect.x + 6.f, thumbRect.y + 6.f, bw, 20.f};
                ren.drawRoundedRect(chip, m_theme->cursorNormal.withAlpha(0.92f * rowOpacity), 10.f);
                const nxui::Vec2 bs = measureTextCached(m_smallFont, badge);
                ren.drawText(badge,
                             {chip.x + (chip.width - bs.x * 0.62f) * 0.5f, chip.y + (chip.height - bs.y * 0.62f) * 0.5f},
                             m_smallFont, nxui::Color(0.02f, 0.05f, 0.10f, rowOpacity), 0.62f);
            }

            // Text column.
            const float rightX = thumbRect.right() + 14.f;
            const float rightW = card.right() - 14.f - rightX;
            const std::vector<std::string> lines = wrapTitle(m_font, track.title, rightW, 0.80f);
            float y = card.y + 14.f;
            for (const auto& line : lines) {
                ren.drawText(line, {rightX, y}, m_font, m_theme->textPrimary.withAlpha(rowOpacity), 0.80f);
                y += 26.f;
            }
            if (!track.author.empty()) {
                ren.drawText(ellipsize(m_smallFont, track.author, rightW, 0.72f), {rightX, y + 2.f}, m_smallFont,
                             m_theme->cursorNormal.withAlpha(0.95f * rowOpacity), 0.72f);
                y += 22.f;
            }

            // Metadata: only what this track really has.
            std::string meta;
            if (track.isDownloaded) {
                meta = "✓ " + i18n.tr("themeshop.music.downloaded", "Downloaded");
                if (track.sizeBytes > 0)
                    meta += " - " + formatBytes(track.sizeBytes);
            } else if (const std::uint64_t est = music::estimatedDownloadBytes(track.duration)) {
                meta = i18n.tr("themeshop.music.est_size_short", "~") + formatBytes(est);
            }
            const nxui::Rect action = musicCardActionRect(card);
            if (!meta.empty() && y + 18.f < action.y + 4.f) {
                ren.drawText(ellipsize(m_smallFont, meta, rightW, 0.68f), {rightX, y + 2.f}, m_smallFont,
                             m_theme->textSecondary.withAlpha(0.88f * rowOpacity), 0.68f);
            }

            // Primary action: what this track can really do.
            std::string btnText;
            TransportGlyph glyph = TransportGlyph::Play;
            bool showGlyph = true;
            if (track.isDownloading) {
                btnText = i18n.tr("themeshop.music.downloading_pct", "Downloading") + " "
                        + std::to_string((int)std::lround(std::clamp(track.downloadProgress, 0.f, 1.f) * 100.f)) + "%";
                showGlyph = false;
            } else if (caps.canPlay) {
                btnText = playingNow ? i18n.tr("themeshop.music.pause", "Pause")
                                     : (isCurrent ? i18n.tr("themeshop.music.resume", "Resume")
                                                  : i18n.tr("themeshop.music.play_track", "Play"));
                glyph = playingNow ? TransportGlyph::Pause : TransportGlyph::Play;
            } else if (caps.canDownload) {
                btnText = i18n.tr("themeshop.music.download", "Download");
                glyph = TransportGlyph::Download;
            } else {
                showGlyph = false;
            }
            if (!btnText.empty()) {
                drawActionButtonChip(ren, m_smallFont, action, showGlyph ? "     " + btnText : btnText, m_theme,
                                     m_theme->textPrimary, rowOpacity,
                                     showSelected ? 1.f : 0.f, showSelected ? 1.f : 0.45f, 0.70f);
                if (showGlyph) {
                    drawTransportGlyph(ren, glyph, action.x + 20.f, action.y + action.height * 0.5f, 11.f,
                                       m_theme->textPrimary.withAlpha(rowOpacity));
                }
                if (track.isDownloading) {
                    const nxui::Rect bar = {action.x + 10.f, action.bottom() - 6.f, (action.width - 20.f), 3.f};
                    ren.drawRoundedRect(bar, m_theme->panelBorder.withAlpha(0.5f * rowOpacity), 1.5f);
                    ren.drawRoundedRect({bar.x, bar.y, bar.width * std::clamp(track.downloadProgress, 0.f, 1.f), bar.height},
                                        m_theme->cursorNormal.withAlpha(rowOpacity), 1.5f);
                }
            }        } else if (isIconTab()) {
            nxui::Color cardFill = m_theme->panelBase.withAlpha((showSelected ? 0.40f : 0.14f) * rowOpacity);
            nxui::Color cardBorder = showSelected
                ? m_theme->cursorNormal.withAlpha(0.95f * rowOpacity)
                : m_theme->panelBorder.withAlpha(0.24f * rowOpacity);
            ren.drawRoundedRect(card, cardFill, 20.f);
            if (showSelected) {
                nxui::Color glow = m_theme->cursorNormal.withAlpha(0.95f * rowOpacity);
                ren.drawRoundedRectOutline(card, glow, 20.f, 2.5f);
                ren.drawRoundedRectOutline(card.expanded(1.5f), glow.withAlpha(0.40f * rowOpacity), 21.5f, 1.5f);
                ren.drawRoundedRectOutline(card.expanded(3.0f), glow.withAlpha(0.18f * rowOpacity), 23.0f, 1.5f);
            } else {
                ren.drawRoundedRectOutline(card, cardBorder, 20.f, 1.0f);
            }

            // Top Badges
            if (installedHere) {
                const std::string label = "✓ " + i18n.tr("themeshop.community.installed", "Instalado");
                float chipWidth = measureTextCached(m_smallFont, label).x * 0.66f + 20.f;
                nxui::Rect chip = {card.x + 10.f, card.y + 10.f, chipWidth, 24.f};
                drawChip(ren, m_smallFont, chip, label,
                         nxui::Color(0.10f, 0.55f, 0.25f, 0.85f),
                         nxui::Color(0.20f, 0.85f, 0.40f, 0.95f),
                         nxui::Color::white(), rowOpacity, 0.66f);
            }
            if (!versionText.empty()) {
                float chipWidth = measureTextCached(m_smallFont, versionText).x * 0.64f + 18.f;
                nxui::Rect versionChip = {card.right() - chipWidth - 10.f, card.y + 10.f, chipWidth, 24.f};
                drawChip(ren, m_smallFont, versionChip, versionText,
                         nxui::Color(0.f, 0.f, 0.f, 0.35f),
                         nxui::Color(1.f, 1.f, 1.f, 0.16f),
                         m_theme->textPrimary, rowOpacity, 0.64f);
            } else if (!sizeText.empty()) {
                float sizeWidth = measureTextCached(m_smallFont, sizeText).x * 0.70f + 16.f;
                nxui::Rect sizeChip = {card.right() - sizeWidth - 10.f, card.y + 10.f, sizeWidth, 24.f};
                drawChip(ren, m_smallFont, sizeChip, sizeText,
                         nxui::Color(0.f, 0.f, 0.f, 0.35f),
                         nxui::Color(1.f, 1.f, 1.f, 0.16f),
                         m_theme->textSecondary, rowOpacity, 0.66f);
            }

            // Server descriptors and card atlases are individual alpha-preserving PNGs.
            float prevH = std::clamp(card.height * 0.35f, 32.f, 50.f);
            nxui::Rect preview = {card.x + 12.f, card.y + 36.f, card.width - 24.f, prevH};
            const auto& iconEntry = m_communityEntries[(size_t)globalIndex];
            const auto* inv = iconInventory(iconEntry.id);
            if (inv && (inv->cardAtlas || !inv->icons.empty())) {
                const std::string token = previewRevisionToken(iconEntry);
                bool renderedAtlas = false;
                bool atlasLoading = false;
                if (inv->cardAtlas && inv->cardAtlas->valid()) {
                    const std::string atlasKey = "atlas:" + inv->cardAtlas->url;
                    primeIconPreview(atlasKey, inv->cardAtlas->url, inv->local, true, token);
                    const auto* atlasTex = iconPreviewTexture(atlasKey);
                    const auto atlasPhase = iconPreviewStalled(atlasKey)
                        ? PreviewPhase::Failed : iconPreviewPhase(atlasKey);
                    if (atlasTex && atlasTex->valid() && atlasTex->width() > 0 && atlasTex->height() > 0) {
                        const size_t iconCount = std::min<size_t>(6, inv->cardAtlas->icons.size());
                        const float cell = iconCount ? preview.width / static_cast<float>(iconCount) : preview.width;
                        for (size_t iconIndex = 0; iconIndex < iconCount; ++iconIndex) {
                            const auto& c = inv->cardAtlas->icons[iconIndex];
                            const float cellBox = std::min(cell - 4.f, preview.height);
                            const nxui::Rect dest{preview.x + cell * iconIndex + (cell - cellBox) * 0.5f,
                                                 preview.y + (preview.height - cellBox) * 0.5f, cellBox, cellBox};
                            nxui::Rect src{c.x, c.y, c.width, c.height};
                            ren.drawTextureSub(atlasTex, src, dest, nxui::Color::white().withAlpha(rowOpacity));
                        }
                        renderedAtlas = true;
                    } else if (atlasPhase == PreviewPhase::Loading || atlasPhase == PreviewPhase::Downloaded) {
                        atlasLoading = true;
                    }
                }

                if (!renderedAtlas) {
                    const bool shouldUseFallback = !inv->cardAtlas || !inv->cardAtlas->valid() || !atlasLoading;
                    if (shouldUseFallback && !inv->icons.empty()) {
                        const size_t iconCount = std::min<size_t>(6, inv->icons.size());
                        const float cell = iconCount ? preview.width / static_cast<float>(iconCount) : preview.width;
                        for (size_t iconIndex = 0; iconIndex < iconCount; ++iconIndex) {
                            const auto& d = inv->icons[iconIndex];
                            const std::string key = (d.isLocal ? "local:" : "remote:") + d.source;
                            primeIconPreview(key, d.source, d.isLocal, false, token);
                            const auto* icon = iconPreviewTexture(key);
                            const float cellBox = std::min(cell - 4.f, preview.height);
                            const nxui::Rect destination{preview.x + cell * iconIndex + (cell - cellBox) * 0.5f,
                                                         preview.y + (preview.height - cellBox) * 0.5f, cellBox, cellBox};
                            if (icon && icon->valid() && icon->width() > 0 && icon->height() > 0) {
                                const float scale = std::min(cellBox / static_cast<float>(icon->width()),
                                                             cellBox / static_cast<float>(icon->height()));
                                const float w = icon->width() * scale;
                                const float h = icon->height() * scale;
                                const nxui::Rect fitDest{destination.x + (cellBox - w) * 0.5f,
                                                         destination.y + (cellBox - h) * 0.5f, w, h};
                                ren.drawTexture(icon, fitDest, nxui::Color::white().withAlpha(rowOpacity));
                            } else {
                                ren.drawRoundedRect(destination, m_theme->panelBase.withAlpha(0.18f * rowOpacity), 8.f);
                            }
                        }
                    } else {
                        const size_t iconCount = inv->cardAtlas ? std::min<size_t>(6, inv->cardAtlas->icons.size()) : 6;
                        const float cell = iconCount ? preview.width / static_cast<float>(iconCount) : preview.width;
                        for (size_t iconIndex = 0; iconIndex < iconCount; ++iconIndex) {
                            const float cellBox = std::min(cell - 4.f, preview.height);
                            const nxui::Rect dest{preview.x + cell * iconIndex + (cell - cellBox) * 0.5f,
                                                 preview.y + (preview.height - cellBox) * 0.5f, cellBox, cellBox};
                            ren.drawRoundedRect(dest, m_theme->panelBase.withAlpha(0.18f * rowOpacity), 8.f);
                        }
                    }
                }
            } else {
                drawThemePreview(ren, m_smallFont, m_theme, preview, previewTexture,
                                 previewLabel, previewLoading, m_uiTime, rowOpacity);
            }

            // Bottom Info: Title, Author, Description
            float textW = card.width - 120.f;
            float titleY = preview.bottom() + 6.f;
            std::string titleFitted = ellipsize(m_font, titleText, textW, 0.82f);
            ren.drawText(titleFitted, {card.x + 12.f, titleY}, m_font,
                         m_theme->textPrimary.withAlpha(rowOpacity), 0.82f);

            float subY = titleY + 18.f;
            if (subY + 14.f <= card.bottom() - 4.f) {
                std::string subFitted = ellipsize(m_smallFont, subtitleText, textW, 0.68f);
                ren.drawText(subFitted, {card.x + 12.f, subY}, m_smallFont,
                             m_theme->textSecondary.withAlpha(0.92f * rowOpacity), 0.68f);
            }

            // Bottom-right Action Button
            nxui::Rect actionRect = {card.right() - 106.f, card.bottom() - 34.f, 96.f, 26.f};
            // The card opens details; this chip is not a separate action.
            std::string btnText = i18n.tr("themeshop.details", "Details");
            drawActionButtonChip(ren, m_smallFont, actionRect, btnText, m_theme,
                                 m_theme->textPrimary, rowOpacity,
                                 showSelected ? 1.f : 0.f, showSelected ? 1.f : 0.35f, 0.68f);
        } else {
            nxui::Color cardFill = m_theme->panelBase.withAlpha((showSelected ? 0.40f : 0.14f) * rowOpacity);
            nxui::Color cardBorder = showSelected
                ? m_theme->cursorNormal.withAlpha(0.95f * rowOpacity)
                : m_theme->panelBorder.withAlpha(0.60f * rowOpacity);

            ren.drawRoundedRect(card, cardFill, 16.f);
            if (showSelected) {
                nxui::Color glow = m_theme->cursorNormal.withAlpha(0.95f * rowOpacity);
                ren.drawRoundedRectOutline(card, glow, 16.f, 2.5f);
                ren.drawRoundedRectOutline(card.expanded(1.5f), glow.withAlpha(0.35f * rowOpacity), 17.5f, 1.5f);
                ren.drawRoundedRectOutline(card.expanded(3.0f), glow.withAlpha(0.15f * rowOpacity), 19.0f, 1.5f);
            } else {
                ren.drawRoundedRectOutline(card, cardBorder, 16.f, 1.0f);
            }

            // Preview occupies 97-98% width (5px inset), 70% height (58px for bottom metadata)
            nxui::Rect previewRect = {card.x + 5.f, card.y + 5.f, card.width - 10.f, card.height - 58.f};

            // Full-width cover crop preview rendering
            if (previewTexture && previewTexture->valid()) {
                if (sheetCols > 0 && sheetRows > 0) {
                    const int total = sheetCols * sheetRows;
                    const int frame = ((int)(m_uiTime * sheetFps)) % total;
                    const float cw = (float)previewTexture->width() / (float)sheetCols;
                    const float ch = (float)previewTexture->height() / (float)sheetRows;
                    const nxui::Rect frameSrc{(frame % sheetCols) * cw, (frame / sheetCols) * ch, cw, ch};
                    nxui::Rect crop = calculateCoverSource(frameSrc, previewRect);
                    ren.drawTextureRoundedSub(previewTexture, crop, previewRect, 10.f, nxui::Color::white().withAlpha(rowOpacity));
                } else {
                    nxui::Rect fullSrc{0.f, 0.f, (float)previewTexture->width(), (float)previewTexture->height()};
                    nxui::Rect crop = calculateCoverSource(fullSrc, previewRect);
                    ren.drawTextureRoundedSub(previewTexture, crop, previewRect, 10.f, nxui::Color::white().withAlpha(rowOpacity));
                }
            } else if (builtInDefaultPreview) {
                drawBuiltInThemePreview(ren, m_smallFont, previewRect, builtInLightPreview, rowOpacity);
            } else {
                drawPreviewPlaceholder(ren, m_smallFont, m_theme, previewRect, previewLabel, previewLoading, m_uiTime, rowOpacity);
            }

            // Badges overlaying preview image:
            // Installed Badge (top-left of preview)
            if (installedHere || activeTheme) {
                const std::string label = activeTheme ? ("✓ " + i18n.tr("themeshop.installed.status_active", "Ativo"))
                                                      : ("✓ " + i18n.tr("themeshop.community.installed", "INSTALADO"));
                float chipWidth = measureTextCached(m_smallFont, label).x * 0.64f + 20.f;
                nxui::Rect chip = {previewRect.x + 10.f, previewRect.y + 8.f, chipWidth, 24.f};
                drawChip(ren, m_smallFont, chip, label,
                         nxui::Color(0.063f, 0.149f, 0.216f, 0.85f), // BADGE_BACKGROUND #102637
                         nxui::Color(0.086f, 0.851f, 1.0f, 0.95f),   // ACCENT_PRIMARY #16D9FF
                         nxui::Color(0.125f, 0.875f, 1.0f, 1.0f),   // BADGE_TEXT #20DFFF
                         rowOpacity, 0.64f);
            }

            // Version Badge (top-right of preview)
            if (!versionText.empty()) {
                float chipWidth = measureTextCached(m_smallFont, versionText).x * 0.64f + 18.f;
                nxui::Rect versionChip = {previewRect.right() - chipWidth - 8.f, previewRect.y + 8.f, chipWidth, 24.f};
                drawChip(ren, m_smallFont, versionChip, versionText,
                         nxui::Color(0.06f, 0.08f, 0.12f, 0.75f),
                         nxui::Color(1.0f, 1.0f, 1.0f, 0.15f),
                         m_theme ? m_theme->textPrimary : nxui::Color::white(),
                         rowOpacity, 0.64f);
            }

            // Title below preview
            std::string titleFitted = ellipsize(m_font, titleText, card.width - 24.f, 0.86f);
            ren.drawText(titleFitted, {card.x + 12.f, previewRect.bottom() + 6.f}, m_font,
                         m_theme->textPrimary.withAlpha(rowOpacity), 0.86f);

            // Metadata below title (Author on left, Size on right)
            float metaY = card.bottom() - 23.f;
            float sizeWidth = 0.f;
            if (!sizeText.empty()) {
                sizeWidth = measureTextCached(m_smallFont, sizeText).x * 0.70f;
                ren.drawText(sizeText, {card.right() - 12.f - sizeWidth, metaY}, m_smallFont,
                             m_theme->textSecondary.withAlpha(0.90f * rowOpacity), 0.70f);
            }

            float authorMaxW = std::max(0.f, card.width - 24.f - sizeWidth - 10.f);
            std::string authorFitted = ellipsize(m_smallFont, subtitleText, authorMaxW, 0.70f);
            ren.drawText(authorFitted, {card.x + 12.f, metaY}, m_smallFont,
                         m_theme->textSecondary.withAlpha(0.90f * rowOpacity), 0.70f);
        }

        // Dedicated custom glow is handled above in showSelected; avoid duplicate white outline
    }

    if (!m_detailOpen && m_focusArea == FocusArea::Content && m_contentFocusArea == ContentFocusArea::Header) {
        auto headerButtons = headerButtonRects(layout, actionCodes);
        if (!headerButtons.empty()) {
            int headerIndex = std::clamp(m_headerButtonIndex, 0, (int)headerButtons.size() - 1);
            m_focusCursor.moveTo(headerButtons[(size_t)headerIndex].expanded(2.f), 20.f, 0.08f);
        }
    }

    int firstVisible = start + 1;
    int lastVisible = end;
    std::string footer = std::to_string(firstVisible) + "–" + std::to_string(lastVisible) + " "
        + i18n.tr("themeshop.page.of", "of") + " " + std::to_string(count);
    ren.drawText(footer,
                 {layout.grid.x + 7.f, layout.pagePrevButton.y + 7.f},
                 m_smallFont,
                 (m_theme ? m_theme->textSecondary : nxui::Color(0.522f, 0.561f, 0.647f)).withAlpha(0.85f * contentOpacity),
                 0.76f);

    float detailT = std::clamp(m_detailSheetAnim.value(), 0.f, 1.f);
    if (!m_detailOpen && detailT <= 0.01f)
        return;

    float detailOpacity = contentOpacity * detailT;
    ren.drawRoundedRect(content, nxui::Color(0.f, 0.f, 0.f, 0.24f * detailOpacity), 26.f);
    nxui::Rect dialog = detailDialogRect(content);
    dialog = scaledRect(dialog, 0.96f + 0.04f * detailT);
    drawLiquidGlassPanel(ren, m_theme, dialog, 24.f, detailOpacity, 1.4f);

    nxui::Rect preview = detailPreviewRect(dialog);
    int detailSheetCols = 0, detailSheetRows = 0;
    float detailSheetFps = 4.f;
    std::string detailTitle;
    std::string detailSubtitle;
    std::string detailInfoA;
    std::string detailInfoB;
    // O tamanho no cartao ganhou linha propria. Junto com o download numa linha
    // so, a frase passava da largura da coluna e as reticencias comiam
    // justamente a metade que interessa a quem esta decidindo se cabe.
    std::string detailInfoBExtra;
    std::string detailInfoC;
    const nxui::Texture* detailPreviewTexture = nullptr;
    PreviewPhase detailPreviewPhase = PreviewPhase::Failed;
    bool detailPreviewRequested = false;
    bool detailBuiltInDefaultPreview = false;
    bool detailBuiltInLightPreview = false;
    int detailScreenshotTotal = 0;
    DetailPreviewControls previewControls = detailPreviewControls(preview);

    if (isMusicTab()) {
        YouTubeClient::TrackItem track;
        if (!selectedMusicTrack(track))
            return;
        detailTitle = track.title;
        detailSubtitle = track.author;
        auto sizeOnCard = [&]() { return track.sizeBytes > 0 ? formatBytes(track.sizeBytes) : std::string(); };
        const bool durationKnown = music::durationSeconds(track.duration) > 0;
        if (track.isDownloaded) {
            detailInfoA = (durationKnown ? i18n.tr("themeshop.music.duration", "Duration: ") + track.duration + "  -  "
                                         : std::string())
                        + i18n.tr("themeshop.music.size", "Size: ") + sizeOnCard();
            detailInfoB = i18n.tr("themeshop.music.status_downloaded", "Saved in sdmc:/config/OmniLaunch/music/");
            detailInfoC = i18n.tr("themeshop.music.status_ready_play", "Ready to play or delete.");
        } else {
            detailInfoA = durationKnown ? i18n.tr("themeshop.music.duration", "Duration: ") + track.duration : std::string();
            const std::uint64_t est = music::estimatedDownloadBytes(track.duration);
            detailInfoB = est ? i18n.tr("themeshop.music.est_size", "Est. Size: ") + formatBytes(est) : std::string();
            detailInfoC = i18n.tr("themeshop.music.status_ready", "Ready to download (.mp3)");
        }
        if (m_musicState.active && !track.localFilePath.empty() && m_musicState.path == track.localFilePath)
            detailInfoC = m_musicState.paused ? i18n.tr("themeshop.music.paused", "Paused")
                                              : i18n.tr("themeshop.music.now_playing", "Playing");
        if (!track.thumbnailUrl.empty()) {
            detailPreviewTexture = m_youTubeClient.thumbnailTexture(track.id);
            auto phase = m_youTubeClient.thumbnailPhase(track.id);
            detailPreviewPhase = (phase == YouTubeClient::PreviewPhase::Ready) ? PreviewPhase::Ready :
                                 (phase == YouTubeClient::PreviewPhase::Downloaded || phase == YouTubeClient::PreviewPhase::Loading) ? PreviewPhase::Loading :
                                 PreviewPhase::Idle;
            if (detailPreviewPhase == PreviewPhase::Idle) {
                m_youTubeClient.primeThumbnail(track.id, track.thumbnailUrl);
                detailPreviewPhase = PreviewPhase::Loading;
            }
            detailPreviewRequested = true;
        } else {
            detailPreviewRequested = false;
            detailPreviewPhase = PreviewPhase::Idle;
        }    } else if (isCommunityTab()) {
        const auto* entry = selectedCommunityThemeEntry();
        if (!entry)
            return;
        detailTitle = entry->name;
        detailSubtitle = entry->author.empty() ? i18n.tr("themeshop.community.author_unknown", "Unknown") : entry->author;
        detailInfoA = i18n.tr("themeshop.community.version", "Version") + std::string(": ")
            + (entry->version.empty() ? i18n.tr("themeshop.community.version_unknown", "Unknown") : entry->version);
        // Where the two sizes belong: the detail screen is where a theme is
        // accepted or refused, and it has room for both. The manifest path this
        // line used to carry is a catalogue implementation detail -- it stays
        // as the fallback for an index that declares no sizes.
        const std::string downloadSize = formatBytes(entry->packageBytes);
        const std::string cardSize = formatBytes(entry->installedBytes);
        if (!downloadSize.empty() || !cardSize.empty()) {
            detailInfoB = i18n.tr("themeshop.community.size", "Size") + std::string(": ");
            if (!downloadSize.empty())
                detailInfoB += downloadSize + " " + i18n.tr("themeshop.catalog.to_download", "to download");
            if (!cardSize.empty())
                detailInfoBExtra = cardSize + " " + i18n.tr("themeshop.catalog.on_card", "on the SD card");
        } else {
            detailInfoB = i18n.tr("themeshop.community.manifest", "Manifest") + std::string(": ")
                + (entry->manifest.empty() ? i18n.tr("themeshop.community.manifest_missing", "Not provided") : entry->manifest);
        }
        // Its own line in place of the screenshot hint: appended to the
        // version line it ran out of the dialog (screenshot 17:30:26).
        std::string iconUpdateLine;
        if (isIconTab()) {
            // Icon packs: what is in the pack and what it costs, downloaded and
            // installed, instead of the theme manifest line.
            const auto* pack = installedIconPack(entry->id);
            detailInfoA.clear();
            detailInfoBExtra.clear();
            if (entry->builtin) {
                detailInfoA = i18n.tr("iconstore.builtin_desc", "The icons that come with OmniLaunch.");
                detailInfoB = i18n.tr("iconstore.builtin_size", "Nothing to download.");
            } else {
                std::string files = entry->files > 0 ? std::to_string(entry->files) : (pack ? std::to_string(pack->files) : std::string());
                if (!files.empty())
                    detailInfoA += files + " " + i18n.tr("iconstore.icons_count", "icons") + "  -  ";
                detailInfoA += i18n.tr("themeshop.community.version", "Version") + ": "
                    + (entry->version.empty() ? i18n.tr("themeshop.community.version_unknown", "Unknown") : entry->version);
                const std::string dl = formatBytes(entry->packageBytes);
                const std::string card = formatBytes(pack ? pack->bytes : entry->installedBytes);
                detailInfoB = i18n.tr("themeshop.community.size", "Size") + std::string(": ")
                    + (dl.empty() ? std::string("-") : dl + " " + i18n.tr("themeshop.catalog.to_download", "to download"));
                if (!card.empty())
                    detailInfoBExtra = card + " " + i18n.tr("themeshop.catalog.on_card", "on the SD card")
                        + (pack ? " (" + i18n.tr("themeshop.community.installed", "Installed") + ")" : std::string());
                if (pack && iconPackHasUpdate(*entry))
                    iconUpdateLine = i18n.tr("iconstore.update_available", "Update available")
                        + (pack->version.empty() || pack->version == entry->version
                               ? std::string()
                               : " (" + pack->version + " > " + entry->version + ")");
            }
        }
        detailScreenshotTotal = detailScreenshotCount();
        std::string detailPreviewPath = currentDetailCommunityPreviewPath();
        // A folha tambem no detalhe e na tela cheia. Ela e a unica coisa que se
        // move: as capturas do tema sao imagens paradas, e um tema animado
        // apresentado por uma foto parada nao mostra o que ele e.
        if (const auto* selected = selectedCommunityThemeEntry()) {
            // As duas folhas, nao so a pequena. A grande tem a mesma grade de
            // celulas -- muda o tamanho de cada uma -- e comparar so com
            // thumbSheet deixava a tela cheia sem colunas nem linhas, o que faz
            // o desenho tratar a folha inteira como uma imagem so e mostrar as
            // vinte celulas de uma vez.
            const bool isSheet =
                (!selected->thumbSheet.empty()   && detailPreviewPath == selected->thumbSheet)
             || (!selected->thumbSheetHd.empty() && detailPreviewPath == selected->thumbSheetHd);
            if (isSheet) {
                detailSheetCols = selected->thumbCols;
                detailSheetRows = selected->thumbRows;
                detailSheetFps  = selected->thumbFps;
            }
        }

        // Qual imagem a tela cheia pediu e em que estado ela esta. A previa
        // sumia sem deixar rastro: "captura indisponivel" e o log sem uma
        // palavra sobre qual arquivo foi pedido.
        if (m_detailFullscreen && detailPreviewPath != m_lastLoggedDetailPath) {
            m_lastLoggedDetailPath = detailPreviewPath;
            DebugLog::log("[themeshop] tela cheia pede %s (estado=%d celulas=%dx%d)",
                          detailPreviewPath.c_str(), (int)communityPreviewPhase(detailPreviewPath),
                          detailSheetCols, detailSheetRows);
        }
        detailPreviewTexture = communityPreviewTexture(detailPreviewPath);
        detailPreviewPhase = communityPreviewPhase(detailPreviewPath);
        detailPreviewRequested = !detailPreviewPath.empty();
        if (!detailPreviewRequested) {
            detailInfoC = i18n.tr("themeshop.community.cover_missing", "No screenshot has been declared for this theme yet.");
        } else if (detailPreviewTexture) {
            detailInfoC = detailScreenshotTotal > 1
                ? i18n.tr("themeshop.community.cover_present", "Use Left/Right to browse screenshots and A for fullscreen.")
                : i18n.tr("themeshop.community.cover_single", "Press A to open this screenshot in fullscreen.");
        } else if (detailPreviewPhase == PreviewPhase::Loading || detailPreviewPhase == PreviewPhase::Downloaded) {
            detailInfoC = i18n.tr("themeshop.community.cover_loading", "Loading theme screenshot...");
        } else {
            detailInfoC = i18n.tr("themeshop.community.cover_unavailable", "The screenshot could not be loaded. Placeholder shown instead.");
        }
        if (isIconTab()) {
            if (const auto* inv = iconInventory(entry->id)) {
                if (!inv->icons.empty()) {
                    const int index = std::clamp(m_detailScreenshotIndex, 0, static_cast<int>(inv->icons.size()) - 1);
                    const auto& icon = inv->icons[static_cast<size_t>(index)];
                    detailInfoC = i18n.tr(icon.labelKey, icon.id.c_str());
                }
            }
        }
        if (!iconUpdateLine.empty())
            detailInfoC = iconUpdateLine;
    } else {
        const auto* entry = selectedThemeShopEntry();
        if (!entry)
            return;
        detailTitle = entry->name;
        std::string author = entry->author.empty()
            ? i18n.tr("themeshop.community.author_unknown", "Unknown")
            : entry->author;
        detailSubtitle = entry->source.empty() ? author : (author + " - " + entry->source);
        detailInfoA = i18n.tr("themeshop.installed.status", "Status") + std::string(": ")
            + (entry->active ? i18n.tr("themeshop.installed.status_active", "Active") : i18n.tr("themeshop.installed.status_available", "Available"));
        detailInfoB = i18n.tr("themeshop.installed.sound", "Bundled Sound Pack") + std::string(": ")
            + (entry->soundPreset.empty() ? i18n.tr("themeshop.installed.sound_none", "None") : entry->soundPreset);
        detailInfoC = entry->removable
            ? i18n.tr("themeshop.installed.remove_hint", "This theme can be removed from the console.")
            : i18n.tr("themeshop.installed.builtin_hint", "This is part of the built-in theme set.");
        detailPreviewRequested = !entry->coverPath.empty();
        detailBuiltInDefaultPreview = entry->id == "builtin:Default Dark" || entry->id == "builtin:Default Light";
        detailBuiltInLightPreview = entry->id == "builtin:Default Light";
        if (detailPreviewRequested) {
            primeInstalledPreview(entry->coverPath);
            detailPreviewTexture = installedPreviewTexture(entry->coverPath);
            detailPreviewPhase = installedPreviewPhase(entry->coverPath);
        }
        if (entry->animatedWallpaper) {
            for (const auto& comm : m_allCommunityEntries) {
                if (comm.id == entry->id && comm.thumbCols > 0 && comm.thumbRows > 0) {
                    const std::string& sheetPath = !comm.thumbSheetHd.empty() ? comm.thumbSheetHd : comm.thumbSheet;
                    if (!sheetPath.empty()) {
                        const auto* sheetTex = communityPreviewTexture(sheetPath);
                        if (sheetTex && sheetTex->valid()) {
                            detailPreviewTexture = sheetTex;
                            detailPreviewPhase = communityPreviewPhase(sheetPath);
                            detailSheetCols = comm.thumbCols;
                            detailSheetRows = comm.thumbRows;
                            detailSheetFps  = comm.thumbFps;
                        }
                    }
                    break;
                }
            }
        }
    }

    bool detailPreviewLoading = detailPreviewPhase == PreviewPhase::Loading || detailPreviewPhase == PreviewPhase::Downloaded;
    std::string detailPreviewLabel = detailPreviewRequested
        ? (detailPreviewLoading
            ? i18n.tr("themeshop.preview.loading", "Loading screenshot...")
            : i18n.tr("themeshop.preview.unavailable", "Screenshot unavailable"))
        : i18n.tr("themeshop.preview.missing", "No screenshot");
    if (isIconTab()) {
        const auto* iconDetail = selectedCommunityThemeEntry();
        const auto* inv = iconDetail ? iconInventory(iconDetail->id) : nullptr;
        if (inv && !inv->icons.empty()) {
            const int totalIcons = static_cast<int>(inv->icons.size());
            const int currentIndex = std::clamp(m_detailScreenshotIndex, 0, totalIcons - 1);
            const auto& currentDesc = inv->icons[static_cast<size_t>(currentIndex)];
            const std::string token = previewRevisionToken(*iconDetail);

            const std::string currentKey = (currentDesc.isLocal ? "local:" : "remote:") + currentDesc.source;
            primeIconPreview(currentKey, currentDesc.source, currentDesc.isLocal, false, token);
            const auto* iconTex = iconPreviewTexture(currentKey);

            const float centerSize = std::max(1.f, std::min({160.f, preview.width * 0.42f, preview.height - 90.f}));
            const float neighborSize = centerSize * 0.53f;
            const float centerX = preview.x + preview.width * 0.5f;
            const float centerY = preview.y + (preview.height - 54.f) * 0.5f;

            if (iconTex && iconTex->valid()) {
                const nxui::Rect center{centerX - centerSize * 0.5f, centerY - centerSize * 0.5f, centerSize, centerSize};
                ren.drawTexture(iconTex, fitTextureRect(center, iconTex), nxui::Color::white().withAlpha(detailOpacity));
            } else {
                drawPreviewPlaceholder(ren, m_smallFont, m_theme, preview, detailPreviewLabel, detailPreviewLoading, m_uiTime, detailOpacity);
            }

            for (int direction : {-1, 1}) {
                const int neighborIndex = currentIndex + direction;
                if (neighborIndex < 0 || neighborIndex >= totalIcons) continue;
                const auto& nDesc = inv->icons[static_cast<size_t>(neighborIndex)];
                const std::string neighborKey = (nDesc.isLocal ? "local:" : "remote:") + nDesc.source;
                primeIconPreview(neighborKey, nDesc.source, nDesc.isLocal, false, token);
                const auto* neighbor = iconPreviewTexture(neighborKey);
                const float x = direction < 0 ? preview.x + 8.f : preview.right() - neighborSize - 8.f;
                const nxui::Rect side{x, centerY - neighborSize * 0.5f, neighborSize, neighborSize};
                if (neighbor && neighbor->valid()) {
                    ren.drawTexture(neighbor, fitTextureRect(side, neighbor), nxui::Color::white().withAlpha(detailOpacity * 0.70f));
                } else {
                    ren.drawRoundedRect(side, m_theme->panelBase.withAlpha(0.20f * detailOpacity), 10.f);
                    ren.drawRoundedRectOutline(side, m_theme->panelBorder.withAlpha(0.28f * detailOpacity), 10.f, 1.f);
                }
            }
            for (int direction : {-2, 2}) {
                const int prefetchIndex = currentIndex + direction;
                if (prefetchIndex >= 0 && prefetchIndex < totalIcons) {
                    const auto& pDesc = inv->icons[static_cast<size_t>(prefetchIndex)];
                    const std::string pKey = (pDesc.isLocal ? "local:" : "remote:") + pDesc.source;
                    primeIconPreview(pKey, pDesc.source, pDesc.isLocal, false, token);
                }
            }
        } else if (detailPreviewTexture && detailPreviewTexture->valid()) {
            const float centerSize = std::max(1.f, std::min({160.f, preview.width * 0.42f, preview.height - 90.f}));
            const float neighborSize = centerSize * 0.53f;
            const float centerX = preview.x + preview.width * 0.5f;
            const float centerY = preview.y + (preview.height - 54.f) * 0.5f;
            const nxui::Rect center{centerX - centerSize * 0.5f, centerY - centerSize * 0.5f,
                                    centerSize, centerSize};
            ren.drawTexture(detailPreviewTexture, fitTextureRect(center, detailPreviewTexture),
                            nxui::Color::white().withAlpha(detailOpacity));
            if (const auto* selected = selectedCommunityThemeEntry()) {
                for (int direction : {-1, 1}) {
                    const int index = m_detailScreenshotIndex + direction;
                    if (index < 0 || index >= (int)selected->screenshots.size()) continue;
                    const auto* neighbor = communityPreviewTexture(selected->screenshots[static_cast<size_t>(index)]);
                    if (!neighbor || !neighbor->valid()) continue;
                    const float x = direction < 0 ? preview.x + 8.f : preview.right() - neighborSize - 8.f;
                    const nxui::Rect side{x, centerY - neighborSize * 0.5f, neighborSize, neighborSize};
                    ren.drawTexture(neighbor, fitTextureRect(side, neighbor),
                                    nxui::Color::white().withAlpha(detailOpacity * 0.70f));
                }
            }
        } else {
            drawPreviewPlaceholder(ren, m_smallFont, m_theme, preview, detailPreviewLabel, detailPreviewLoading, m_uiTime, detailOpacity);
        }
    } else {
        drawThemePreview(ren,
                         m_smallFont,
                         m_theme,
                         preview,
                         detailPreviewTexture,
                         detailPreviewLabel,
                         detailPreviewLoading,
                         m_uiTime,
                         detailOpacity,
                         detailSheetCols, detailSheetRows, detailSheetFps,
                         detailBuiltInDefaultPreview, detailBuiltInLightPreview);
    }

    if (isCommunityTab() && detailPreviewRequested) {
        auto previewButtons = detailPreviewControlRects(previewControls, preview, detailScreenshotTotal);
        if (detailScreenshotTotal > 1) {
            bool canGoPrev = m_detailScreenshotIndex > 0;
            bool canGoNext = m_detailScreenshotIndex + 1 < detailScreenshotTotal;
            drawActionButtonChip(ren,
                                 m_smallFont,
                                 previewControls.prev,
                                 i18n.tr("themeshop.preview.prev", "Prev"),
                                 m_theme,
                                 canGoPrev ? m_theme->textPrimary : m_theme->textSecondary,
                                 detailOpacity,
                                 0.f,
                                 canGoPrev ? 0.24f : 0.f,
                                 0.78f);
            drawActionButtonChip(ren,
                                 m_smallFont,
                                 previewControls.next,
                                 i18n.tr("themeshop.preview.next", "Next"),
                                 m_theme,
                                 canGoNext ? m_theme->textPrimary : m_theme->textSecondary,
                                 detailOpacity,
                                 0.f,
                                 canGoNext ? 0.24f : 0.f,
                                 0.78f);
            drawChip(ren,
                     m_smallFont,
                     previewControls.counter,
                     std::to_string(m_detailScreenshotIndex + 1) + " / " + std::to_string(detailScreenshotTotal),
                     nxui::Color(0.f, 0.f, 0.f, 0.22f),
                     m_theme->panelBorder.withAlpha(0.20f),
                     m_theme->textPrimary,
                     detailOpacity,
                     0.68f);
        }

        if (m_detailFocusArea == DetailFocusArea::Preview && !previewButtons.empty()) {
            m_focusCursor.moveTo(preview.expanded(4.f), 20.f, 0.08f);
        }
    }

    float infoBlockHeight = (isCommunityTab() && !activeTransferState().label().empty()) ? 272.f : 224.f;
    // A linha extra do tamanho empurra o resto para baixo, entao o bloco cresce
    // junto -- senao a ultima linha sai pela borda do dialogo.
    if (!detailInfoBExtra.empty())
        infoBlockHeight += 32.f;
    nxui::Rect infoBounds = {
        preview.right() + 24.f,
        dialog.y + 26.f,
        dialog.right() - preview.right() - 46.f,
        dialog.height - 122.f
    };
    nxui::Rect info = {
        infoBounds.x,
        infoBounds.y + std::max(0.f, (infoBounds.height - infoBlockHeight) * 0.5f),
        infoBounds.width,
        infoBlockHeight
    };
    ren.drawText(ellipsize(m_font, detailTitle, info.width, 1.10f),
                 {info.x, info.y + 2.f},
                 m_font,
                 m_theme->textPrimary.withAlpha(detailOpacity),
                 1.10f);
    ren.drawText(ellipsize(m_smallFont, detailSubtitle, info.width, 0.84f),
                 {info.x, info.y + 44.f},
                 m_smallFont,
                 m_theme->textSecondary.withAlpha(0.90f * detailOpacity),
                 0.84f);

    ren.drawText(ellipsize(m_smallFont, detailInfoA, info.width, 0.80f),
                 {info.x, info.y + 108.f},
                 m_smallFont,
                 m_theme->textPrimary.withAlpha(detailOpacity),
                 0.80f);
    ren.drawText(ellipsize(m_smallFont, detailInfoB, info.width, 0.76f),
                 {info.x, info.y + 150.f},
                 m_smallFont,
                 m_theme->textSecondary.withAlpha(0.92f * detailOpacity),
                 0.76f);
    float infoCy = info.y + 190.f;
    if (!detailInfoBExtra.empty()) {
        ren.drawText(ellipsize(m_smallFont, detailInfoBExtra, info.width, 0.76f),
                     {info.x, info.y + 182.f},
                     m_smallFont,
                     m_theme->textSecondary.withAlpha(0.92f * detailOpacity),
                     0.76f);
        infoCy = info.y + 222.f;
    }
    ren.drawText(ellipsize(m_smallFont, detailInfoC, info.width, 0.76f),
                 {info.x, infoCy},
                 m_smallFont,
                 m_theme->textSecondary.withAlpha(0.92f * detailOpacity),
                 0.76f);

    if (isCommunityTab() && !activeTransferState().label().empty()) {
        const ThemeTransferState& transfer = activeTransferState();
        nxui::Color statusColor = m_theme->textSecondary;
        if (transfer.isRunning())
            statusColor = m_theme->textPrimary;
        else if (transfer.isReady())
            statusColor = nxui::Color(0.62f, 0.96f, 0.72f, 1.f);
        else if (transfer.hasFailed())
            statusColor = nxui::Color(1.f, 0.56f, 0.52f, 1.f);

        ren.drawText(ellipsize(m_smallFont, transferLabel(transfer), info.width - 24.f, 0.76f),
                     {info.x + 24.f, info.y + 236.f},
                     m_smallFont,
                     statusColor.withAlpha(detailOpacity),
                     0.76f);
        if (transfer.isRunning()) {
            drawSpinner(ren,
                        {info.x + 10.f, info.y + 246.f},
                        7.f,
                        m_uiTime,
                        m_theme->cursorNormal,
                        detailOpacity);
        }
    }

    float fullscreenT = std::clamp(m_detailFullscreenAnim.value(), 0.f, 1.f);
    bool fullscreenVisible = m_detailFullscreen || fullscreenT > 0.01f;
    if (fullscreenVisible) {
        FullscreenOverlayLayout fullscreen = makeFullscreenOverlayLayout(content);
        nxui::Rect animatedPreview = lerpRect(preview, fullscreen.preview, fullscreenT);
        ren.drawRoundedRect(content, nxui::Color(0.f, 0.f, 0.f, 0.58f * detailOpacity * fullscreenT), 26.f);
        drawThemePreview(ren,
                         m_smallFont,
                         m_theme,
                         animatedPreview,
                         detailPreviewTexture,
                         detailPreviewLabel,
                         detailPreviewLoading,
                         m_uiTime,
                         detailOpacity,
                         detailSheetCols, detailSheetRows, detailSheetFps);

        drawActionButtonChip(ren,
                             m_smallFont,
                             fullscreen.close,
                             i18n.tr("button.close", "Close"),
                             m_theme,
                             m_theme->textPrimary,
                             detailOpacity * fullscreenT,
                             0.f,
                             0.38f,
                             0.84f);

        if (detailScreenshotTotal > 1) {
            drawActionButtonChip(ren,
                                 m_smallFont,
                                 fullscreen.prev,
                                 i18n.tr("themeshop.preview.prev", "Prev"),
                                 m_theme,
                                 m_theme->textPrimary,
                                 detailOpacity * fullscreenT,
                                 0.f,
                                 0.32f,
                                 0.84f);
            drawActionButtonChip(ren,
                                 m_smallFont,
                                 fullscreen.next,
                                 i18n.tr("themeshop.preview.next", "Next"),
                                 m_theme,
                                 m_theme->textPrimary,
                                 detailOpacity * fullscreenT,
                                 0.f,
                                 0.32f,
                                 0.84f);
            drawChip(ren,
                     m_smallFont,
                     fullscreen.counter,
                     std::to_string(m_detailScreenshotIndex + 1) + " / " + std::to_string(detailScreenshotTotal),
                     nxui::Color(0.f, 0.f, 0.f, 0.50f),
                     nxui::Color(1.f, 1.f, 1.f, 0.24f),
                     m_theme->textPrimary,
                     detailOpacity * fullscreenT,
                     0.70f);
        }

        m_focusCursor.moveTo(fullscreen.close.expanded(2.f), 20.f, 0.08f);
        return;
    }

    std::vector<std::string> buttonLabels;
    if (isMusicTab()) {
        YouTubeClient::TrackItem track;
        if (selectedMusicTrack(track)) {
            const auto caps = music::capabilitiesFor(track);
            const bool current = m_musicState.active && !track.localFilePath.empty()
                && m_musicState.path == track.localFilePath;
            if (track.isDownloading) {
                buttonLabels.push_back(i18n.tr("themeshop.music.downloading", "Downloading..."));
            } else if (caps.canPlay) {
                buttonLabels.push_back(current ? (m_musicState.paused ? i18n.tr("themeshop.music.resume", "Resume")
                                                                       : i18n.tr("themeshop.music.pause", "Pause"))
                                               : i18n.tr("themeshop.music.play_track", "Play"));
            } else if (caps.canDownload) {
                buttonLabels.push_back(i18n.tr("themeshop.music.download_action", "Download Track (.mp3)"));
            }
            if (caps.canRemove) {
                buttonLabels.push_back(m_musicDeleteArmedId == track.id
                                           ? i18n.tr("themeshop.music.delete_again", "Press again to delete")
                                           : i18n.tr("themeshop.music.delete_track", "Delete Track"));
            }
        }
    } else if (isIconTab()) {
        const auto* entry = selectedCommunityThemeEntry();
        if (entry && entry->builtin) {
            buttonLabels.push_back(iconPackActive(*entry) ? i18n.tr("iconstore.in_use", "In use")
                                                          : i18n.tr("iconstore.apply", "Apply Icons"));
        } else if (entry && installedIconPack(entry->id) && iconPackHasUpdate(*entry)) {
            buttonLabels.push_back(i18n.tr("iconstore.update", "Update"));
            buttonLabels.push_back(iconPackActive(*entry) ? i18n.tr("iconstore.in_use", "In use")
                                                          : i18n.tr("iconstore.apply", "Apply Icons"));
            buttonLabels.push_back(i18n.tr("iconstore.remove", "Remove Icons"));
        } else if (entry && installedIconPack(entry->id)) {
            buttonLabels.push_back(iconPackActive(*entry) ? i18n.tr("iconstore.in_use", "In use")
                                                          : i18n.tr("iconstore.apply", "Apply Icons"));
            buttonLabels.push_back(i18n.tr("iconstore.remove", "Remove Icons"));
        } else {
            buttonLabels.push_back(i18n.tr("themeshop.community.install", "Install"));
            buttonLabels.push_back(i18n.tr("themeshop.community.download_apply", "Download + Apply"));
        }
    } else if (isCommunityTab()) {
        const auto* catalogueEntry = selectedCommunityThemeEntry();
        const bool alreadyInstalled =
            catalogueEntry && installedEntryForCatalogue(catalogueEntry->id) != nullptr;
        if (alreadyInstalled) {
            buttonLabels.push_back(i18n.tr("themeshop.installed.apply", "Apply Theme"));
            buttonLabels.push_back(i18n.tr("themeshop.installed.remove", "Remove Theme"));
        } else {
            buttonLabels.push_back(i18n.tr("themeshop.community.install", "Install"));
            buttonLabels.push_back(i18n.tr("themeshop.community.download_apply", "Download + Apply"));
        }
    } else {
        buttonLabels.push_back(i18n.tr("themeshop.installed.apply", "Apply Theme"));
        const auto* entry = selectedThemeShopEntry();
        if (entry && entry->removable)
            buttonLabels.push_back(i18n.tr("themeshop.installed.remove", "Remove Theme"));
    }

    auto buttons = detailButtonRects(dialog, (int)buttonLabels.size());
    bool disableCommunityButtons = isCommunityTab() && activeTransferState().isRunning();
    for (int i = 0; i < (int)buttons.size(); ++i) {
        bool selectedButton = !disableCommunityButtons && (i == m_detailButtonIndex) && (m_detailFocusArea == DetailFocusArea::Buttons);
        nxui::Color textColor = disableCommunityButtons ? m_theme->textSecondary : m_theme->textPrimary;
        drawActionButtonChip(ren,
                             m_smallFont,
                             buttons[(size_t)i],
                             buttonLabels[(size_t)i],
                             m_theme,
                             textColor,
                             contentOpacity,
                             selectedButton ? 1.f : 0.f,
                             disableCommunityButtons ? 0.f : (selectedButton ? 1.f : 0.18f),
                             0.84f);
        if (selectedButton) {
            ren.drawRoundedRectOutline(buttons[(size_t)i].expanded(2.f),
                                       m_theme->cursorNormal.withAlpha(0.95f * contentOpacity),
                                       20.f, 2.5f);
            ren.drawRoundedRectOutline(buttons[(size_t)i].expanded(4.f),
                                       m_theme->cursorNormal.withAlpha(0.40f * contentOpacity),
                                       22.f, 1.5f);
        }
    }

    if (!(isCommunityTab() && m_detailFocusArea == DetailFocusArea::Preview && detailPreviewRequested)
        && !buttons.empty() && !disableCommunityButtons) {
        m_focusCursor.moveTo(buttons[(size_t)std::clamp(m_detailButtonIndex, 0, (int)buttons.size() - 1)].expanded(2.f),
                             20.f,
                             0.08f);
    }
}
