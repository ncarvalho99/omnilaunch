#pragma once

// The Cinematic Hero dossier painter. It depends only on the nxui drawing
// vocabulary (Rect/Color/Vec2 and a handful of draw calls), never on SDL,
// deko3d or Horizon, so the game screen and the offline preview harness run
// the same drawing code. The screen supplies resolved strings, textures and
// theme colours; this file decides every position.

#include "DossierLogic.hpp"

#include <nxui/core/Types.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace dossier {

enum class Icon { Gallery, Artwork, Mods, Cheats, Rename, Port, Delete };

template <class TexT>
struct PaintInput {
    nxui::Rect panel{0.f, 0.f, 1280.f, 720.f};
    float opacity = 1.f;
    nxui::Color cursor{0.30f, 0.52f, 1.f, 1.f};
    nxui::Color border{1.f, 1.f, 1.f, 0.2f};

    const TexT* hero = nullptr;            // wide backdrop (manual, SteamGridDB or screenshot)
    const TexT* cover = nullptr;           // portrait/square fallback, contained, never cropped
    const TexT* logo = nullptr;
    nxui::Rect logoBounds{0.f, 0.f, 0.f, 0.f}; // visible pixels of the logo, in texture pixels

    std::string title;                     // heading when there is no logo
    std::string meta;                      // publisher . year . platform
    int metascore = -1;                    // <0: none
    std::string metascoreLabel;
    std::string userScore;                 // already formatted, empty: none
    std::vector<std::string> chips;        // at most three curated tags
    bool favorite = false;

    std::vector<std::string> actionLabels; // last one is the destructive action
    std::vector<Icon> actionIcons;
    int selectedAction = 0;
    Zone focus = Zone::Actions;

    std::string descriptionTitle;
    std::string description;
    std::string readMore;
    bool descriptionExpanded = false;
    int scrollLine = 0;

    int selectedShot = 0;
    std::vector<const TexT*> shots;        // one entry per screenshot, null while loading

    std::string timeTitle;
    std::vector<std::pair<std::string, std::string>> timeFacts;
    std::vector<std::pair<std::string, std::string>> localFacts;

    bool imageExpanded = false;
    const TexT* expanded = nullptr;
    std::string loadingText;
};

struct PaintOutput {
    std::vector<nxui::Rect> actions;
    std::vector<std::pair<int, nxui::Rect>> thumbs;
    nxui::Rect summary{0.f, 0.f, 0.f, 0.f};
    int summaryMaxScroll = 0;
    int scrollLine = 0;
    bool statsCardDrawn = false;
    nxui::Rect statsCard{0.f, 0.f, 0.f, 0.f};
    nxui::Rect coverRect{0.f, 0.f, 0.f, 0.f};
    float toolbarY = 0.f;
};

template <class FontT>
std::string ellipsize(FontT* font, const std::string& text, float maxWidth, float scale) {
    if (!font || text.empty() || font->measure(text).x * scale <= maxWidth) return text;
    std::string result = text;
    // Remove whole UTF-8 sequences so a multi-byte letter is never split.
    auto popChar = [](std::string& s) {
        if (s.empty()) return;
        s.pop_back();
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
    };
    while (!result.empty() && font->measure(result + "...").x * scale > maxWidth) popChar(result);
    return result.empty() ? "..." : result + "...";
}

template <class FontT>
std::vector<std::string> wrapText(FontT* font, const std::string& text, float maxWidth,
                                  float scale, int maxLines) {
    std::vector<std::string> lines;
    if (!font || text.empty() || maxLines <= 0) return lines;
    std::string word;
    std::vector<std::string> words;
    for (char c : text) {
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
            if (!word.empty()) words.push_back(std::move(word));
            word.clear();
        } else {
            word.push_back(c);
        }
    }
    if (!word.empty()) words.push_back(std::move(word));
    for (const auto& w : words) {
        if (lines.empty()) { lines.push_back(w); continue; }
        std::string candidate = lines.back() + " " + w;
        if (font->measure(candidate).x * scale <= maxWidth) { lines.back() = std::move(candidate); continue; }
        if (static_cast<int>(lines.size()) >= maxLines) {
            lines.back() = ellipsize(font, lines.back() + " " + w, maxWidth, scale);
            break;
        }
        lines.push_back(w);
    }
    return lines;
}

template <class Ren>
void drawStar(Ren& ren, const nxui::Vec2& center, float outerRadius, const nxui::Color& color) {
    const float innerRadius = outerRadius * 0.382f;
    constexpr int kPoints = 5;
    nxui::Vec2 outer[kPoints];
    nxui::Vec2 inner[kPoints];
    constexpr float kPi = 3.14159265358979323846f;
    for (int i = 0; i < kPoints; ++i) {
        const float angleOuter = -kPi * 0.5f + i * (2.f * kPi / kPoints);
        const float angleInner = angleOuter + (kPi / kPoints);
        outer[i] = {center.x + outerRadius * std::cos(angleOuter), center.y + outerRadius * std::sin(angleOuter)};
        inner[i] = {center.x + innerRadius * std::cos(angleInner), center.y + innerRadius * std::sin(angleInner)};
    }
    for (int i = 0; i < kPoints; ++i) {
        const int prevInner = (i + kPoints - 1) % kPoints;
        ren.drawTriangle(center, outer[i], inner[i], color);
        ren.drawTriangle(center, inner[prevInner], outer[i], color);
    }
}

// Toolbar glyphs built from primitives so they follow the icon colour and need
// no asset. Each fits a ~20 px box around (cx, cy).
template <class Ren>
void drawActionIcon(Ren& ren, Icon icon, float cx, float cy, const nxui::Color& c, const nxui::Color& hole) {
    switch (icon) {
    case Icon::Gallery:
        ren.drawRectOutline({cx - 9.f, cy - 7.f, 18.f, 14.f}, c, 1.6f);
        ren.drawTriangle({cx - 7.f, cy + 5.f}, {cx - 1.f, cy - 3.f}, {cx + 4.f, cy + 5.f}, c);
        ren.drawTriangle({cx + 1.f, cy + 5.f}, {cx + 5.f, cy - 1.f}, {cx + 8.f, cy + 5.f}, c);
        ren.drawCircle({cx + 4.f, cy - 3.f}, 1.8f, c, 10);
        break;
    case Icon::Artwork: // palette
        ren.drawCircle({cx, cy}, 9.f, c, 20);
        ren.drawCircle({cx - 3.5f, cy - 2.5f}, 1.7f, hole, 8);
        ren.drawCircle({cx + 1.f, cy - 4.5f}, 1.7f, hole, 8);
        ren.drawCircle({cx + 4.5f, cy - 0.5f}, 1.7f, hole, 8);
        ren.drawCircle({cx + 2.5f, cy + 5.f}, 2.6f, hole, 10);
        break;
    case Icon::Mods: // puzzle piece
        ren.drawRect({cx - 7.f, cy - 5.f, 14.f, 13.f}, c);
        ren.drawCircle({cx, cy - 7.f}, 3.2f, c, 12);
        ren.drawCircle({cx + 8.f, cy + 1.f}, 3.2f, c, 12);
        ren.drawCircle({cx - 7.f, cy + 2.f}, 2.4f, hole, 10);
        break;
    case Icon::Cheats: // bolt
        ren.drawTriangle({cx + 3.f, cy - 10.f}, {cx - 6.f, cy + 2.f}, {cx + 1.f, cy + 2.f}, c);
        ren.drawTriangle({cx - 1.f, cy - 1.f}, {cx + 6.f, cy - 1.f}, {cx - 3.f, cy + 10.f}, c);
        break;
    case Icon::Rename: // pencil
        ren.drawLine({cx - 7.f, cy + 7.f}, {cx + 5.f, cy - 5.f}, c, 4.f);
        ren.drawTriangle({cx - 9.f, cy + 9.f}, {cx - 8.f, cy + 3.f}, {cx - 3.f, cy + 8.f}, c);
        ren.drawLine({cx + 6.f, cy - 7.f}, {cx + 8.f, cy - 5.f}, c, 3.f);
        break;
    case Icon::Port: // gear
        ren.drawCircle({cx, cy}, 7.f, c, 18);
        ren.drawCircle({cx, cy}, 3.f, hole, 12);
        for (int i = 0; i < 4; ++i) {
            const float a = 0.7853982f + i * 1.5707963f;
            ren.drawLine({cx + std::cos(a) * 6.f, cy + std::sin(a) * 6.f},
                         {cx + std::cos(a) * 10.f, cy + std::sin(a) * 10.f}, c, 3.f);
        }
        break;
    case Icon::Delete: // bin
        ren.drawRectOutline({cx - 6.f, cy - 4.f, 12.f, 13.f}, c, 1.6f);
        ren.drawLine({cx - 8.f, cy - 6.f}, {cx + 8.f, cy - 6.f}, c, 1.8f);
        ren.drawLine({cx - 2.f, cy - 1.f}, {cx - 2.f, cy + 6.f}, c, 1.4f);
        ren.drawLine({cx + 2.f, cy - 1.f}, {cx + 2.f, cy + 6.f}, c, 1.4f);
        break;
    }
}

template <class Ren, class FontT, class TexT>
PaintOutput paint(Ren& ren, FontT* font, FontT* small, const PaintInput<TexT>& in) {
    PaintOutput out;
    const float opacity = in.opacity;
    const nxui::Rect panel = in.panel;
    const nxui::Color primary(0.96f, 0.98f, 1.f, opacity);
    const nxui::Color secondary(0.75f, 0.82f, 0.88f, 0.96f * opacity);
    const nxui::Color surface(0.015f, 0.055f, 0.08f, 0.88f * opacity);
    const float x = panel.x + 65.f, y = panel.y + 40.f;
    const float leftWidth = 725.f;

    auto coverSub = [](const TexT& t, const nxui::Rect& dst, float ax, float ay) {
        const Box b = coverSource(static_cast<float>(t.width()), static_cast<float>(t.height()), dst.width, dst.height, ax, ay);
        return nxui::Rect{b.x, b.y, b.w, b.h};
    };
    auto fit = [](const nxui::Rect& r, const TexT& t) {
        const Box b = fitInside(static_cast<float>(t.width()), static_cast<float>(t.height()), {r.x, r.y, r.width, r.height});
        return nxui::Rect{b.x, b.y, b.w, b.h};
    };

    // ---- statistics geometry first: a contained cover must stay clear of it ----
    const float cardHeight = statsCardHeight(static_cast<int>(in.timeFacts.size()), static_cast<int>(in.localFacts.size()));
    const bool hasStats = cardHeight > 0.f;

    // ---- backdrop -------------------------------------------------------
    const bool wideHero = in.hero && isBackdropAspect(in.hero->width(), in.hero->height());
    if (wideHero) {
        ren.drawRect(panel, nxui::Color(0.015f, 0.035f, 0.05f, opacity));
        // The UI sits on the left, so a cropped ultra-wide hero keeps its right
        // side: that is where the subject of the artwork is.
        ren.drawTextureSub(in.hero, coverSub(*in.hero, panel, 0.8f, 0.5f), panel, nxui::Color::white().withAlpha(opacity));
    } else {
        // No wide art: a neutral cinematic wash instead of a flat black field.
        ren.drawGradientRect(panel, nxui::Color(0.055f, 0.115f, 0.155f, opacity), nxui::Color(0.012f, 0.03f, 0.05f, opacity));
    }
    // Left-to-right contrast falloff. The native gradient is vertical only, so
    // it is built from many narrow strips: coarse strips showed visible bands.
    constexpr int strips = 128;
    for (int i = 0; i < strips; ++i) {
        const float t = (i + 0.5f) / strips;
        const float alpha = 0.90f * std::pow(1.f - t, 2.2f);
        ren.drawRect({panel.x + panel.width * i / strips, panel.y, panel.width / strips, panel.height},
                     nxui::Color(0.f, 0.025f, 0.04f, alpha * opacity));
    }
    // Bottom shade begins high enough to sit behind the synopsis and strip.
    ren.drawGradientRect({panel.x, panel.y + panel.height * 0.40f, panel.width, panel.height * 0.60f},
                         nxui::Color(0.f, 0.02f, 0.03f, 0.f), nxui::Color(0.f, 0.02f, 0.03f, 0.92f * opacity));

    // ---- identity: layout flows from what exists (no reserved empty slab) ---
    float yy = y;
    if (in.favorite)
        drawStar(ren, {x + leftWidth - 10.f, y + 22.f}, 11.f, nxui::Color(1.0f, 0.84f, 0.20f, 0.98f * opacity));
    if (in.logo && in.logoBounds.width > 0.f && in.logoBounds.height > 0.f) {
        const Box fitted = fitTopLeft(in.logoBounds.width, in.logoBounds.height, {x, yy, 440.f, 180.f});
        ren.drawTextureSub(in.logo, in.logoBounds, {fitted.x, fitted.y, fitted.w, fitted.h},
                           nxui::Color::white().withAlpha(opacity));
        yy += fitted.h + 12.f;
    } else {
        ren.drawText(ellipsize(font, in.title, leftWidth - 20.f, 1.25f), {x, yy + 6.f}, font, primary, 1.25f);
        yy += 56.f;
    }
    if (!in.meta.empty()) {
        ren.drawText(ellipsize(small, in.meta, leftWidth - 20.f, 0.68f), {x, yy}, small, secondary, 0.68f);
        yy += 30.f;
    }
    const bool hasBadge = in.metascore >= 0;
    if (hasBadge || !in.userScore.empty() || !in.chips.empty()) {
        float chipX = x;
        const float rowH = 36.f;
        if (hasBadge) {
            // The strongest element of the row: a ring tinted by the score.
            const nxui::Color ring = in.metascore >= 75 ? nxui::Color(0.35f, 0.82f, 0.45f, opacity)
                                   : in.metascore >= 50 ? nxui::Color(0.95f, 0.78f, 0.25f, opacity)
                                                        : nxui::Color(0.92f, 0.35f, 0.35f, opacity);
            const float r = 18.f, cx = chipX + r, cy = yy + rowH * 0.5f;
            ren.drawCircle({cx, cy}, r, ring, 28);
            ren.drawCircle({cx, cy}, r - 3.f, nxui::Color(0.015f, 0.05f, 0.07f, 0.95f * opacity), 28);
            const std::string n = std::to_string(in.metascore);
            const float nw = small->measure(n).x * 0.80f;
            ren.drawText(n, {cx - nw * 0.5f, cy - 9.f}, small, primary, 0.80f);
            const float lw = small->measure(in.metascoreLabel).x * 0.74f;
            ren.drawText(in.metascoreLabel, {chipX + 2.f * r + 8.f, cy - 8.f}, small, primary, 0.74f);
            chipX += 2.f * r + 8.f + lw + 18.f;
        }
        std::vector<std::string> items;
        if (!in.userScore.empty()) items.push_back(in.userScore);
        for (const auto& c : in.chips) items.push_back(c);
        std::vector<float> widths;
        for (const auto& c : items) widths.push_back(std::min(190.f, small->measure(c).x * 0.64f + 24.f));
        // A chip is placed only when its whole width fits; the rest overflow.
        const int fitting = chipsThatFit(widths, 8.f, x + leftWidth - chipX, static_cast<int>(widths.size()));
        for (int i = 0; i < fitting; ++i) {
            nxui::Rect r{chipX, yy + 3.f, widths[static_cast<std::size_t>(i)], 30.f};
            ren.drawRoundedRect(r, surface, 11.f);
            ren.drawText(ellipsize(small, items[static_cast<std::size_t>(i)], r.width - 20.f, 0.64f),
                         {r.x + 10.f, r.y + 7.f}, small, i == 0 && !in.userScore.empty() ? secondary : primary, 0.64f);
            chipX += r.width + 8.f;
        }
        yy += rowH + 10.f;
    }

    // ---- toolbar --------------------------------------------------------
    const float actionY = yy + 8.f;
    out.toolbarY = actionY;
    const int actionCount = static_cast<int>(in.actionLabels.size());
    const float actionW = leftWidth / std::max(1, actionCount);
    ren.drawRoundedRect({x, actionY, leftWidth, 60.f}, surface, 14.f);
    for (int i = 0; i < actionCount; ++i) {
        nxui::Rect r{x + i * actionW, actionY, actionW, 60.f};
        out.actions.push_back(r);
        const bool selected = in.focus == Zone::Actions && in.selectedAction == i;
        if (selected) {
            ren.drawRoundedRect(r.shrunk(2.f), in.cursor.withAlpha(0.20f * opacity), 12.f);
            ren.drawRoundedRectOutline(r.shrunk(2.f), in.cursor.withAlpha(opacity), 12.f, 2.f);
        }
        if (i > 0) ren.drawRect({r.x, r.y + 12.f, 1.f, r.height - 24.f}, secondary.withAlpha(0.2f * opacity));
        const bool destructive = i == actionCount - 1;
        const nxui::Color tint = destructive ? nxui::Color(1.f, 0.38f, 0.38f, opacity) : primary;
        const Icon icon = static_cast<std::size_t>(i) < in.actionIcons.size() ? in.actionIcons[static_cast<std::size_t>(i)] : Icon::Gallery;
        const float cx = r.x + r.width * 0.5f;
        drawActionIcon(ren, icon, cx, r.y + 21.f, tint, nxui::Color(0.015f, 0.055f, 0.08f, 0.95f * opacity));
        const std::string label = ellipsize(small, in.actionLabels[static_cast<std::size_t>(i)], r.width - 12.f, 0.62f);
        const float lw = small->measure(label).x * 0.62f;
        ren.drawText(label, {cx - lw * 0.5f, r.y + 38.f}, small, tint, 0.62f);
    }

    // ---- synopsis -------------------------------------------------------
    const float summaryY = actionY + 72.f;
    const nxui::Rect summary{x, summaryY, leftWidth, 100.f};
    out.summary = summary;
    ren.drawText(in.descriptionTitle, {summary.x + 12.f, summary.y + 6.f}, small, primary, 0.74f);
    auto lines = wrapText(small, in.description, summary.width - 28.f, 0.64f, 4096);
    const int visible = 3;
    out.summaryMaxScroll = std::max(0, static_cast<int>(lines.size()) - visible);
    out.scrollLine = in.descriptionExpanded ? std::clamp(in.scrollLine, 0, out.summaryMaxScroll) : 0;
    const bool truncated = !in.descriptionExpanded && static_cast<int>(lines.size()) > visible;
    for (int i = 0; i < visible && i + out.scrollLine < static_cast<int>(lines.size()); ++i) {
        std::string ln = lines[static_cast<std::size_t>(i + out.scrollLine)];
        if (truncated && i == visible - 1) {
            // Cut at a word boundary: "islan..." reads as a rendering bug.
            const float room = summary.width - 28.f;
            while (!ln.empty() && small->measure(ln + "...").x * 0.64f > room) {
                const auto sp = ln.find_last_of(' ');
                ln = sp == std::string::npos ? std::string() : ln.substr(0, sp);
            }
            ln += "...";
        }
        ren.drawText(ln, {summary.x + 12.f, summary.y + 32.f + i * 21.f}, small, secondary, 0.64f);
    }
    if (static_cast<int>(lines.size()) > visible) {
        const std::string indicator = in.descriptionExpanded
            ? std::to_string(out.scrollLine + 1) + "-" +
              std::to_string(std::min(static_cast<int>(lines.size()), out.scrollLine + visible)) + "/" +
              std::to_string(lines.size())
            : in.readMore;
        const float iw = small->measure(indicator).x * 0.68f;
        ren.drawText(indicator, {summary.right() - iw - 4.f, summary.y + 6.f}, small, primary, 0.68f);
    }
    if (in.focus == Zone::Summary)
        ren.drawRoundedRectOutline(summary, in.cursor.withAlpha(opacity), 12.f, 2.f);

    // ---- screenshots ----------------------------------------------------
    const int total = static_cast<int>(in.shots.size());
    const int start = std::max(0, std::min(in.selectedShot - 3, total - 4));
    const int count = std::min(4, total);
    const float thumbW = (leftWidth - 24.f) / 4.f;
    for (int i = 0; i < count; ++i) {
        const int idx = start + i;
        nxui::Rect r{x + i * (thumbW + 8.f), summary.bottom() + 16.f, thumbW, 94.f};
        out.thumbs.emplace_back(idx, r);
        ren.drawRoundedRect(r, surface, 10.f);
        if (const TexT* t = in.shots[static_cast<std::size_t>(idx)])
            ren.drawTextureSubRounded(t, coverSub(*t, r, 0.5f, 0.5f), r, 10.f, nxui::Color::white().withAlpha(opacity));
        if (idx == in.selectedShot && in.focus == Zone::Screenshots)
            ren.drawRoundedRectOutline(r, in.cursor.withAlpha(opacity), 10.f, 3.f);
    }

    // ---- contained cover (no wide art) ------------------------------------
    float statsY = actionY;
    const TexT* coverTex = wideHero ? nullptr : (in.cover ? in.cover : (in.hero ? in.hero : nullptr));
    if (coverTex) {
        // Right column: the cover on top, the statistics card beneath it, so the
        // two never overlap. The cover shrinks to leave room for the card.
        const float maxH = std::clamp(672.f - 16.f - cardHeight - 36.f, 120.f, 400.f);
        const nxui::Rect box{930.f, 36.f, 290.f, maxH};
        const nxui::Rect placed = fit(box, *coverTex);
        out.coverRect = placed;
        ren.drawTexture(coverTex, placed, nxui::Color::white().withAlpha(0.9f * opacity));
        statsY = placed.bottom() + 16.f;
    }

    // ---- statistics card ------------------------------------------------
    // Sized from its rows: a fixed height clipped the richest case and left a
    // slab when the catalogue had no times (fixed in 1401ed28, kept here).
    if (hasStats) {
        const nxui::Rect card{panel.right() - 358.f, statsY, 328.f, cardHeight};
        out.statsCardDrawn = true;
        out.statsCard = card;
        ren.drawRoundedRect(card, surface, 16.f);
        ren.drawRoundedRectOutline(card, in.border.withAlpha(0.55f * opacity), 16.f, 1.f);
        float fy = card.y + 18.f;
        if (!in.timeFacts.empty()) {
            ren.drawText(in.timeTitle, {card.x + 18.f, fy}, small, primary, 0.68f);
            fy += 25.f;
            const float cellW = (card.width - 36.f) / static_cast<float>(in.timeFacts.size());
            for (std::size_t i = 0; i < in.timeFacts.size(); ++i) {
                const float cx = card.x + 18.f + static_cast<float>(i) * cellW;
                ren.drawText(ellipsize(small, in.timeFacts[i].first, cellW - 6.f, 0.60f), {cx, fy}, small, secondary, 0.60f);
                ren.drawText(ellipsize(small, in.timeFacts[i].second, cellW - 6.f, 0.80f), {cx, fy + 17.f}, small, primary, 0.80f);
            }
            fy += 46.f;
        }
        const float localW = (card.width - 36.f) * 0.5f;
        for (std::size_t i = 0; i < in.localFacts.size(); ++i) {
            const float lx = card.x + 18.f + static_cast<float>(i % 2) * localW;
            const float ly = fy + static_cast<float>(i / 2) * 46.f;
            ren.drawText(ellipsize(small, in.localFacts[i].first, localW - 8.f, 0.60f), {lx, ly}, small, secondary, 0.60f);
            ren.drawText(ellipsize(small, in.localFacts[i].second, localW - 8.f, 0.80f), {lx, ly + 17.f}, small, primary, 0.80f);
        }
    }

    // ---- expanded screenshot --------------------------------------------
    if (in.imageExpanded) {
        ren.drawRect(panel, nxui::Color(0.f, 0.f, 0.f, 0.96f * opacity));
        const nxui::Rect view = panel.shrunk(50.f);
        if (in.expanded)
            ren.drawTexture(in.expanded, fit(view, *in.expanded), nxui::Color::white().withAlpha(opacity));
        else
            ren.drawText(in.loadingText, {view.x + 20.f, view.y + 20.f}, font, primary, 0.8f);
    }
    return out;
}

} // namespace dossier
