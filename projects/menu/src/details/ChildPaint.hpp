#pragma once

// Cinematic child-screen painters (Gallery, Active artwork, Mods, Cheats).
// Like DossierPaint.hpp they depend only on nxui drawing types, so the screens
// and the offline preview harness execute the same layout code. They share the
// dossier's vocabulary (hero backdrop with contrast falloff, dark navy surfaces,
// restrained radii, accent focus outline) but each screen owns its composition.
// The hero texture is borrowed from the dossier that stays open underneath; no
// child screen owns or uploads a backdrop of its own.

#include "DossierPaint.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace childpaint {

struct Palette {
    nxui::Color primary, secondary, muted, surface, surfaceRaised, accent, border, amber, danger, good;
};

inline Palette palette(float opacity, const nxui::Color& cursor, const nxui::Color& border) {
    return {
        {0.96f, 0.98f, 1.f, opacity},
        {0.78f, 0.85f, 0.91f, 0.96f * opacity},
        {0.62f, 0.70f, 0.78f, 0.92f * opacity},
        {0.015f, 0.055f, 0.08f, 0.90f * opacity},
        {0.04f, 0.10f, 0.15f, 0.96f * opacity},
        {cursor.r, cursor.g, cursor.b, opacity},
        {border.r, border.g, border.b, 0.55f * opacity},
        {0.98f, 0.72f, 0.25f, opacity},
        {1.f, 0.42f, 0.42f, opacity},
        {0.38f, 0.86f, 0.55f, opacity},
    };
}

inline int windowStart(int selected, int count, int visible) {
    return std::clamp(selected - visible / 2, 0, std::max(0, count - visible));
}

// Hero backdrop plus the shared contrast treatment. A bright wallpaper never
// reaches the text: the base is dimmed, the left side falls off further and the
// content sits on dark surfaces regardless.
template <class Ren, class TexT>
void backdrop(Ren& ren, const nxui::Rect& panel, const TexT* hero, float opacity) {
    const bool wide = hero && dossier::isBackdropAspect(hero->width(), hero->height());
    if (wide) {
        ren.drawRect(panel, nxui::Color(0.015f, 0.035f, 0.05f, opacity));
        const dossier::Box b = dossier::coverSource(static_cast<float>(hero->width()), static_cast<float>(hero->height()),
                                                    panel.width, panel.height, 0.8f, 0.5f);
        ren.drawTextureSub(hero, nxui::Rect{b.x, b.y, b.w, b.h}, panel, nxui::Color::white().withAlpha(opacity));
    } else {
        ren.drawGradientRect(panel, nxui::Color(0.055f, 0.115f, 0.155f, opacity), nxui::Color(0.012f, 0.03f, 0.05f, opacity));
    }
    ren.drawRect(panel, nxui::Color(0.f, 0.02f, 0.035f, 0.50f * opacity));
    constexpr int strips = 48;
    for (int i = 0; i < strips; ++i) {
        const float t = (i + 0.5f) / strips;
        ren.drawRect({panel.x + panel.width * i / strips, panel.y, panel.width / strips + 1.f, panel.height},
                     nxui::Color(0.f, 0.025f, 0.04f, 0.45f * std::pow(1.f - t, 2.f) * opacity));
    }
    ren.drawGradientRect({panel.x, panel.y + panel.height * 0.55f, panel.width, panel.height * 0.45f},
                         nxui::Color(0.f, 0.02f, 0.03f, 0.f), nxui::Color(0.f, 0.02f, 0.03f, 0.85f * opacity));
    // Header scrim: title, sub-title, filter chips and hint text are drawn straight on the
    // wallpaper, so they get their own dark band. Without it a bright wallpaper drops the
    // sub-title to ~4:1, the explanation line to ~2.7:1 and the build hint to ~1.7:1.
    ren.drawRect({panel.x, panel.y, panel.width, 142.f}, nxui::Color(0.f, 0.02f, 0.03f, 0.80f * opacity));
    ren.drawGradientRect({panel.x, panel.y + 142.f, panel.width, 36.f},
                         nxui::Color(0.f, 0.02f, 0.03f, 0.80f * opacity), nxui::Color(0.f, 0.02f, 0.03f, 0.f));
}

template <class Ren, class FontT>
float header(Ren& ren, FontT* font, FontT* small, const Palette& p, const std::string& heading,
             const std::string& sub, float x, float y, float maxWidth) {
    ren.drawText(dossier::ellipsize(font, heading, maxWidth, 1.2f), {x, y}, font, p.primary, 1.2f);
    ren.drawText(dossier::ellipsize(small, sub, maxWidth, 0.72f), {x, y + 42.f}, small, p.secondary, 0.72f);
    return y + 72.f;
}

template <class Ren, class FontT>
float badge(Ren& ren, FontT* small, const Palette& p, const std::string& text, float x, float y,
            const nxui::Color& tint, float maxWidth = 260.f) {
    const std::string t = dossier::ellipsize(small, text, maxWidth - 20.f, 0.62f);
    const float w = small->measure(t).x * 0.62f + 20.f;
    ren.drawRoundedRect({x, y, w, 26.f}, p.surface, 10.f);
    ren.drawRoundedRectOutline({x, y, w, 26.f}, nxui::Color(tint.r, tint.g, tint.b, 0.7f * tint.a), 10.f, 1.f);
    ren.drawText(t, {x + 10.f, y + 5.f}, small, tint, 0.62f);
    return w;
}

// State is carried by text as well as colour and knob position.
template <class Ren, class FontT>
void stateSwitch(Ren& ren, FontT* small, const Palette& p, float right, float cy, bool on,
                 const std::string& onText, const std::string& offText) {
    constexpr float w = 54.f, h = 26.f, knob = 20.f;
    const nxui::Rect track{right - w, cy - h * 0.5f, w, h};
    const nxui::Color c = on ? p.good : nxui::Color(0.45f, 0.48f, 0.53f, p.primary.a);
    ren.drawRoundedRect(track, nxui::Color(c.r, c.g, c.b, 0.92f * c.a), h * 0.5f);
    ren.drawRoundedRect({track.x + (on ? w - knob - 3.f : 3.f), track.y + 3.f, knob, knob},
                        nxui::Color::white().withAlpha(p.primary.a), knob * 0.5f);
    const std::string& label = on ? onText : offText;
    const float lw = small->measure(label).x * 0.66f;
    ren.drawText(label, {track.x - 10.f - lw, cy - 8.f}, small, on ? p.good : p.secondary, 0.66f);
}

enum class ButtonStyle { Primary, Secondary, Danger };

template <class Ren, class FontT>
void button(Ren& ren, FontT* font, const Palette& p, const nxui::Rect& r, const std::string& label,
            ButtonStyle style, bool focused, bool enabled) {
    nxui::Color fill = style == ButtonStyle::Primary ? nxui::Color(0.10f, 0.30f, 0.62f, 0.96f * p.primary.a)
                     : style == ButtonStyle::Danger ? nxui::Color(0.28f, 0.07f, 0.09f, 0.92f * p.primary.a)
                                                    : p.surfaceRaised;
    const nxui::Color edge = style == ButtonStyle::Danger ? p.danger : p.accent;
    if (!enabled) fill.a *= 0.55f;
    ren.drawRoundedRect(r, fill, 12.f);
    ren.drawRoundedRectOutline(r, nxui::Color(edge.r, edge.g, edge.b, (focused ? 1.f : 0.42f) * edge.a), 12.f, focused ? 3.f : 1.f);
    const std::string t = dossier::ellipsize(font, label, r.width - 28.f, 0.78f);
    const float tw = font->measure(t).x * 0.78f;
    const nxui::Color tc = !enabled ? p.muted : (style == ButtonStyle::Danger ? p.danger : p.primary);
    ren.drawText(t, {r.x + (r.width - tw) * 0.5f, r.y + r.height * 0.5f - 11.f}, font, tc, 0.78f);
}

template <class Ren>
void surface(Ren& ren, const Palette& p, const nxui::Rect& r) {
    ren.drawRoundedRect(r, p.surface, 16.f);
    ren.drawRoundedRectOutline(r, p.border, 16.f, 1.f);
}

template <class Ren>
void rowFrame(Ren& ren, const Palette& p, const nxui::Rect& r, bool selected, bool focused = true) {
    ren.drawRoundedRect(r, selected ? p.surfaceRaised : nxui::Color(0.03f, 0.08f, 0.12f, 0.62f * p.primary.a), 12.f);
    if (selected && focused) ren.drawRoundedRectOutline(r, p.accent, 12.f, 2.5f);
}

// ------------------------------------------------------------------- Mods --

struct ModRow {
    std::string name, kind;
    bool enabled = false;
    std::string technical{};
};

template <class TexT>
struct ModsInput {
    nxui::Rect panel{0.f, 0.f, 1280.f, 720.f};
    float opacity = 1.f;
    nxui::Color cursor{0.30f, 0.52f, 1.f, 1.f}, border{1.f, 1.f, 1.f, 0.4f};
    const TexT* hero = nullptr;
    std::string heading, gameTitle;
    std::string totalLabel, enabledLabel, disabledLabel, onText, offText, restartNotice;
    std::string detailsTitle, toggleEnable, toggleDisable, removeLabel, emptyText;
    std::vector<ModRow> rows;
    int selected = 0;
    bool listFocused = true; // false while a detail-panel button owns focus
};

struct ListOutput {
    std::vector<std::pair<int, nxui::Rect>> rows;
    nxui::Rect primary{0.f, 0.f, 0.f, 0.f};   // toggle / apply
    nxui::Rect secondary{0.f, 0.f, 0.f, 0.f}; // remove / restore
    nxui::Rect list{0.f, 0.f, 0.f, 0.f};
    nxui::Rect details{0.f, 0.f, 0.f, 0.f};
    int visible = 0;
    int start = 0;
};

template <class Ren, class FontT, class TexT>
ListOutput paintMods(Ren& ren, FontT* font, FontT* small, const ModsInput<TexT>& in) {
    ListOutput out;
    const Palette p = palette(in.opacity, in.cursor, in.border);
    backdrop(ren, in.panel, in.hero, in.opacity);
    const float x = in.panel.x + 48.f;
    header(ren, font, small, p, in.heading, in.gameTitle, x, in.panel.y + 32.f, 700.f);

    int enabled = 0;
    for (const auto& r : in.rows) enabled += r.enabled ? 1 : 0;
    float cx = x;
    const float chipY = in.panel.y + 108.f;
    cx += badge(ren, small, p, in.totalLabel + " " + std::to_string(in.rows.size()), cx, chipY, p.secondary) + 8.f;
    cx += badge(ren, small, p, in.enabledLabel + " " + std::to_string(enabled), cx, chipY, p.good) + 8.f;
    badge(ren, small, p, in.disabledLabel + " " + std::to_string(in.rows.size() - static_cast<std::size_t>(enabled)), cx, chipY, p.muted);

    const nxui::Rect list{x, in.panel.y + 150.f, 790.f, 470.f};
    const nxui::Rect details{x + 790.f + 24.f, list.y, in.panel.right() - (x + 790.f + 24.f) - 48.f, list.height};
    out.list = list;
    out.details = details;
    surface(ren, p, list);
    surface(ren, p, details);
    if (in.rows.empty()) {
        ren.drawText(dossier::ellipsize(font, in.emptyText, list.width - 48.f, 0.82f), {list.x + 24.f, list.y + 32.f}, font, p.secondary, 0.82f);
        return out;
    }

    constexpr float rowH = 58.f, gap = 4.f;
    out.visible = std::max(1, static_cast<int>((list.height - 20.f) / (rowH + gap)));
    out.start = windowStart(in.selected, static_cast<int>(in.rows.size()), out.visible);
    const int end = std::min(static_cast<int>(in.rows.size()), out.start + out.visible);
    for (int i = out.start; i < end; ++i) {
        const auto& row = in.rows[static_cast<std::size_t>(i)];
        const nxui::Rect r{list.x + 10.f, list.y + 10.f + static_cast<float>(i - out.start) * (rowH + gap), list.width - 20.f, rowH};
        out.rows.emplace_back(i, r);
        rowFrame(ren, p, r, i == in.selected, in.listFocused);
        const float textW = r.width - 24.f - 190.f;
        ren.drawText(dossier::ellipsize(font, row.name, textW, 0.74f), {r.x + 16.f, r.y + 6.f}, font, p.primary, 0.74f);
        badge(ren, small, p, row.kind, r.x + 16.f, r.y + 31.f, p.secondary, 170.f);
        stateSwitch(ren, small, p, r.right() - 16.f, r.y + rowH * 0.5f, row.enabled,
                    in.enabledLabel, in.disabledLabel);
    }
    if (static_cast<int>(in.rows.size()) > out.visible)
        ren.drawText(std::to_string(in.selected + 1) + "/" + std::to_string(in.rows.size()),
                     {list.right() - 74.f, list.bottom() - 26.f}, small, p.muted, 0.6f);

    const auto& sel = in.rows[static_cast<std::size_t>(std::clamp(in.selected, 0, static_cast<int>(in.rows.size()) - 1))];
    float dy = details.y + 18.f;
    ren.drawText(in.detailsTitle, {details.x + 18.f, dy}, small, p.muted, 0.64f);
    dy += 28.f;
    const auto nameLines = dossier::wrapText(font, sel.name, details.width - 36.f, 0.72f, 2);
    for (const auto& ln : nameLines) { ren.drawText(ln, {details.x + 18.f, dy}, font, p.primary, 0.72f); dy += 30.f; }
    dy += 4.f;
    badge(ren, small, p, sel.kind, details.x + 18.f, dy, p.secondary, details.width - 36.f);
    dy += 40.f;
    ren.drawText(sel.enabled ? in.enabledLabel : in.disabledLabel, {details.x + 18.f, dy}, font, sel.enabled ? p.good : p.secondary, 0.9f);
    dy += 40.f;
    const auto notice = dossier::wrapText(small, in.restartNotice, details.width - 36.f, 0.62f, 4);
    for (const auto& ln : notice) { ren.drawText(ln, {details.x + 18.f, dy}, small, p.muted, 0.62f); dy += 21.f; }
    if (!sel.technical.empty()) {
        dy += 8.f;
        const auto lines = dossier::wrapText(small, sel.technical, details.width - 36.f, 0.55f, 2);
        for (const auto& ln : lines) { ren.drawText(ln, {details.x + 18.f, dy}, small, p.muted, 0.55f); dy += 18.f; }
    }
    out.primary = {details.x + 18.f, details.bottom() - 146.f, details.width - 36.f, 50.f};
    out.secondary = {details.x + 18.f, details.bottom() - 68.f, details.width - 36.f, 50.f};
    return out;
}

// Buttons need the selection's focus; the screen passes it separately so the
// painter stays a pure function of layout.
template <class Ren, class FontT>
void paintModsButtons(Ren& ren, FontT* font, const Palette& p, const ListOutput& out, bool enabled,
                      const std::string& toggleLabel, const std::string& removeLabel, int focus) {
    // focus: 0 list row, 1 toggle button, 2 remove button.
    if (out.primary.width <= 0.f) return;
    button(ren, font, p, out.primary, toggleLabel, ButtonStyle::Secondary, focus == 1, true);
    ren.drawRect({out.primary.x + 18.f, out.primary.bottom() + 11.f, out.primary.width - 36.f, 1.f}, p.border);
    button(ren, font, p, out.secondary, removeLabel, ButtonStyle::Danger, focus == 2, enabled);
}

// ----------------------------------------------------------------- Cheats --

struct CheatRow {
    std::string name, subtitle;
    bool enabled = false, master = false;
};

template <class TexT>
struct CheatsInput {
    nxui::Rect panel{0.f, 0.f, 1280.f, 720.f};
    float opacity = 1.f;
    nxui::Color cursor{0.30f, 0.52f, 1.f, 1.f}, border{1.f, 1.f, 1.f, 0.4f};
    const TexT* hero = nullptr;
    std::string heading, gameTitle, buildLabel, buildId, activeLabel, onText, offText, masterLabel;
    std::string detailsTitle, previewTitle, emptyText, emptyPath, toggleAllLabel, buildHint;
    int buildIndex = 0, buildCount = 0;
    std::vector<CheatRow> rows;
    std::vector<std::string> previewLines;
    int previewTotal = 0;
    std::string previewMore;
    int selected = 0;
};

template <class Ren, class FontT, class TexT>
ListOutput paintCheats(Ren& ren, FontT* font, FontT* small, const CheatsInput<TexT>& in) {
    ListOutput out;
    const Palette p = palette(in.opacity, in.cursor, in.border);
    backdrop(ren, in.panel, in.hero, in.opacity);
    const float x = in.panel.x + 48.f;
    header(ren, font, small, p, in.heading, in.gameTitle, x, in.panel.y + 32.f, 700.f);

    int active = 0;
    for (const auto& r : in.rows) active += r.enabled && !r.master ? 1 : 0;
    float cx = x;
    const float chipY = in.panel.y + 108.f;
    std::string build = in.buildLabel + " " + std::to_string(in.buildIndex + 1) + "/" + std::to_string(std::max(1, in.buildCount));
    if (!in.buildId.empty()) build += "  " + in.buildId;
    cx += badge(ren, small, p, build, cx, chipY, p.secondary, 420.f) + 8.f;
    badge(ren, small, p, in.activeLabel + " " + std::to_string(active) + "/" + std::to_string(in.rows.size()), cx, chipY, p.good);
    if (in.buildCount > 1) {
        const float hw = small->measure(in.buildHint).x * 0.6f;
        ren.drawText(in.buildHint, {in.panel.right() - 48.f - hw, chipY + 5.f}, small, p.muted, 0.6f);
    }

    const nxui::Rect list{x, in.panel.y + 150.f, 790.f, 470.f};
    const nxui::Rect details{x + 790.f + 24.f, list.y, in.panel.right() - (x + 790.f + 24.f) - 48.f, list.height};
    out.list = list;
    out.details = details;
    surface(ren, p, list);
    surface(ren, p, details);
    if (in.rows.empty()) {
        ren.drawText(dossier::ellipsize(font, in.emptyText, list.width - 48.f, 0.88f), {list.x + 24.f, list.y + 32.f}, font, p.primary, 0.88f);
        ren.drawText(dossier::ellipsize(small, in.emptyPath, list.width - 48.f, 0.62f), {list.x + 24.f, list.y + 76.f}, small, p.secondary, 0.62f);
        return out;
    }

    constexpr float rowH = 58.f, gap = 4.f;
    out.visible = std::max(1, static_cast<int>((list.height - 20.f) / (rowH + gap)));
    out.start = windowStart(in.selected, static_cast<int>(in.rows.size()), out.visible);
    const int end = std::min(static_cast<int>(in.rows.size()), out.start + out.visible);
    for (int i = out.start; i < end; ++i) {
        const auto& row = in.rows[static_cast<std::size_t>(i)];
        const nxui::Rect r{list.x + 10.f, list.y + 10.f + static_cast<float>(i - out.start) * (rowH + gap), list.width - 20.f, rowH};
        out.rows.emplace_back(i, r);
        rowFrame(ren, p, r, i == in.selected);
        const float textW = r.width - 24.f - 150.f;
        ren.drawText(dossier::ellipsize(font, row.name, textW, 0.74f), {r.x + 16.f, r.y + 6.f}, font, p.primary, 0.74f);
        if (row.master)
            badge(ren, small, p, in.masterLabel, r.x + 16.f, r.y + 31.f, p.amber, 170.f);
        else
            ren.drawText(dossier::ellipsize(small, row.subtitle, textW, 0.62f), {r.x + 16.f, r.y + 34.f}, small, p.muted, 0.62f);
        stateSwitch(ren, small, p, r.right() - 16.f, r.y + rowH * 0.5f, row.enabled, in.onText, in.offText);
    }
    if (static_cast<int>(in.rows.size()) > out.visible)
        ren.drawText(std::to_string(in.selected + 1) + "/" + std::to_string(in.rows.size()),
                     {list.right() - 74.f, list.bottom() - 26.f}, small, p.muted, 0.6f);

    const auto& sel = in.rows[static_cast<std::size_t>(std::clamp(in.selected, 0, static_cast<int>(in.rows.size()) - 1))];
    float dy = details.y + 18.f;
    ren.drawText(in.detailsTitle, {details.x + 18.f, dy}, small, p.muted, 0.64f);
    dy += 28.f;
    for (const auto& ln : dossier::wrapText(font, sel.name, details.width - 36.f, 0.72f, 2)) {
        ren.drawText(ln, {details.x + 18.f, dy}, font, p.primary, 0.72f);
        dy += 30.f;
    }
    dy += 2.f;
    if (sel.master) { badge(ren, small, p, in.masterLabel, details.x + 18.f, dy, p.amber, details.width - 36.f); dy += 34.f; }
    ren.drawText(sel.enabled ? in.onText : in.offText, {details.x + 18.f, dy}, font, sel.enabled ? p.good : p.secondary, 0.9f);
    dy += 42.f;
    ren.drawText(in.previewTitle, {details.x + 18.f, dy}, small, p.muted, 0.64f);
    dy += 24.f;
    const nxui::Rect box{details.x + 18.f, dy, details.width - 36.f, details.bottom() - dy - 86.f};
    ren.drawRoundedRect(box, nxui::Color(0.f, 0.02f, 0.035f, 0.82f * in.opacity), 10.f);
    const int lines = std::max(1, static_cast<int>((box.height - 16.f) / 21.f));
    for (int i = 0; i < lines && i < static_cast<int>(in.previewLines.size()); ++i)
        ren.drawText(dossier::ellipsize(small, in.previewLines[static_cast<std::size_t>(i)], box.width - 20.f, 0.6f),
                     {box.x + 10.f, box.y + 8.f + static_cast<float>(i) * 21.f}, small, p.secondary, 0.6f);
    if (in.previewTotal > std::min(lines, static_cast<int>(in.previewLines.size())))
        ren.drawText(in.previewMore, {box.x + 10.f, box.bottom() - 22.f}, small, p.muted, 0.58f);
    out.primary = {details.x + 18.f, details.bottom() - 62.f, details.width - 36.f, 46.f};
    button(ren, font, p, out.primary, in.toggleAllLabel, ButtonStyle::Secondary, false, true);
    return out;
}

// ---------------------------------------------------------------- Gallery --

template <class TexT>
struct GalleryInput {
    nxui::Rect panel{0.f, 0.f, 1280.f, 720.f};
    float opacity = 1.f;
    nxui::Color cursor{0.30f, 0.52f, 1.f, 1.f}, border{1.f, 1.f, 1.f, 0.4f};
    const TexT* hero = nullptr;
    std::string heading, gameTitle;
    std::string coversLabel, backgroundsLabel, explanation;
    int category = 0;           // 0 covers, 1 backgrounds
    int tabFocus = -1;          // segment focused with the controller, or -1
    // thumbnails of the current page
    std::vector<const TexT*> thumbs;
    std::vector<bool> thumbLoading;
    int selectedThumb = -1;     // local index
    bool stripFocused = false;
    const TexT* preview = nullptr; // large preview texture of the selection
    bool previewLoading = false;
    std::string phaseText;      // loading / failed / empty, when no artwork to show
    std::string author, attribution, dimensions, positionText;
    // panel
    std::string panelTitle, appliesTo, currentLabel, currentValue, dimensionLabel;
    std::string applyLabel, previewLabel, restoreLabel, pendingLabel;
    int panelFocus = -1;        // 0 apply, 1 preview, 2 restore, -1 none
    bool applyEnabled = false, applyPending = false, restoreEnabled = false;
    bool custom = false;
};

struct GalleryOutput {
    nxui::Rect tabs[2]{};
    std::vector<nxui::Rect> thumbs;
    nxui::Rect apply{}, previewBtn{}, restore{}, dimension{}, previewBox{}, panel{};
};

template <class Ren, class FontT, class TexT>
GalleryOutput paintGallery(Ren& ren, FontT* font, FontT* small, const GalleryInput<TexT>& in) {
    GalleryOutput out;
    const Palette p = palette(in.opacity, in.cursor, in.border);
    backdrop(ren, in.panel, in.hero, in.opacity);
    const float x = in.panel.x + 48.f;
    const float y = in.panel.y + 28.f;
    header(ren, font, small, p, in.heading, in.gameTitle, x, y, 520.f);

    // Segmented selector: purpose first, provider terminology second.
    const float segW = 190.f, segH = 44.f, segY = y + 2.f, segX = x + 560.f;
    ren.drawRoundedRect({segX, segY, segW * 2.f, segH}, p.surface, 12.f);
    ren.drawRoundedRectOutline({segX, segY, segW * 2.f, segH}, p.border, 12.f, 1.f);
    const std::string labels[2] = {in.coversLabel, in.backgroundsLabel};
    for (int i = 0; i < 2; ++i) {
        const nxui::Rect r{segX + segW * static_cast<float>(i), segY, segW, segH};
        out.tabs[i] = r;
        const bool on = i == in.category;
        if (on) ren.drawRoundedRect(r.shrunk(3.f), nxui::Color(0.10f, 0.30f, 0.62f, 0.96f * in.opacity), 10.f);
        if (in.tabFocus == i) ren.drawRoundedRectOutline(r.shrunk(1.f), p.accent, 11.f, 3.f);
        const std::string t = dossier::ellipsize(font, labels[i], r.width - 20.f, 0.72f);
        const float tw = font->measure(t).x * 0.72f;
        ren.drawText(t, {r.x + (r.width - tw) * 0.5f, r.y + 10.f}, font, on ? p.primary : p.secondary, 0.72f);
    }
    ren.drawText(dossier::ellipsize(small, in.explanation, in.panel.right() - 48.f - segX, 0.62f),
                 {segX, segY + segH + 10.f}, small, p.secondary, 0.62f);

    // Left/main area: large preview, then the thumbnail strip.
    const nxui::Rect previewBox{x, in.panel.y + 124.f, 770.f, 330.f};
    out.previewBox = previewBox;
    surface(ren, p, previewBox);
    const nxui::Rect inner = previewBox.shrunk(12.f);
    if (in.preview) {
        const dossier::Box b = dossier::fitInside(static_cast<float>(in.preview->width()), static_cast<float>(in.preview->height()),
                                                  {inner.x, inner.y, inner.width, inner.height});
        ren.drawTextureSubRounded(in.preview, nxui::Rect{0.f, 0.f, static_cast<float>(in.preview->width()), static_cast<float>(in.preview->height())},
                                  nxui::Rect{b.x, b.y, b.w, b.h}, 12.f, nxui::Color::white().withAlpha(in.opacity));
    } else {
        const std::string t = in.phaseText.empty() ? std::string() : in.phaseText;
        ren.drawText(dossier::ellipsize(font, t, inner.width - 40.f, 0.86f), {inner.x + 20.f, inner.y + inner.height * 0.5f - 12.f}, font, p.secondary, 0.86f);
    }
    if (!in.positionText.empty()) {
        const float pw = small->measure(in.positionText).x * 0.62f;
        ren.drawText(in.positionText, {previewBox.right() - pw - 20.f, previewBox.bottom() - 28.f}, small, p.secondary, 0.62f);
    }

    const int n = static_cast<int>(in.thumbs.size());
    const float stripY = previewBox.bottom() + 14.f, thumbH = 128.f, gapT = 10.f;
    const float thumbW = n > 0 ? (previewBox.width - gapT * 5.f) / 6.f : 0.f;
    for (int i = 0; i < n; ++i) {
        const nxui::Rect r{x + static_cast<float>(i) * (thumbW + gapT), stripY, thumbW, thumbH};
        out.thumbs.push_back(r);
        ren.drawRoundedRect(r, p.surface, 10.f);
        if (const TexT* t = in.thumbs[static_cast<std::size_t>(i)]) {
            const dossier::Box b = dossier::fitInside(static_cast<float>(t->width()), static_cast<float>(t->height()),
                                                      {r.x + 5.f, r.y + 5.f, r.width - 10.f, r.height - 10.f});
            ren.drawTextureSubRounded(t, nxui::Rect{0.f, 0.f, static_cast<float>(t->width()), static_cast<float>(t->height())},
                                      nxui::Rect{b.x, b.y, b.w, b.h}, 8.f, nxui::Color::white().withAlpha(in.opacity));
        } else if (static_cast<std::size_t>(i) < in.thumbLoading.size() && in.thumbLoading[static_cast<std::size_t>(i)]) {
            ren.drawText("...", {r.x + r.width * 0.5f - 10.f, r.y + r.height * 0.5f - 10.f}, small, p.muted, 0.8f);
        }
        const bool sel = i == in.selectedThumb;
        if (sel)
            ren.drawRoundedRectOutline(r, in.stripFocused ? p.accent : p.secondary, 10.f, in.stripFocused ? 3.5f : 2.f);
    }

    // Right/contextual area.
    const nxui::Rect panel{x + 770.f + 24.f, in.panel.y + 124.f, in.panel.right() - (x + 770.f + 24.f) - 48.f, 330.f + 14.f + thumbH};
    out.panel = panel;
    surface(ren, p, panel);
    float dy = panel.y + 18.f;
    ren.drawText(dossier::ellipsize(font, in.panelTitle, panel.width - 36.f, 0.82f), {panel.x + 18.f, dy}, font, p.primary, 0.82f);
    dy += 38.f;
    badge(ren, small, p, in.appliesTo, panel.x + 18.f, dy, p.accent, panel.width - 36.f);
    dy += 36.f;
    ren.drawText(in.currentLabel, {panel.x + 18.f, dy}, small, p.muted, 0.62f);
    ren.drawText(dossier::ellipsize(small, in.currentValue, panel.width - 36.f, 0.7f), {panel.x + 18.f, dy + 20.f}, small,
                 in.custom ? p.good : p.secondary, 0.7f);
    dy += 52.f;
    if (!in.author.empty()) {
        ren.drawText(dossier::ellipsize(small, in.author, panel.width - 36.f, 0.64f), {panel.x + 18.f, dy}, small, p.secondary, 0.64f);
        dy += 22.f;
    }
    ren.drawText(dossier::ellipsize(small, in.dimensionLabel + ": " + in.dimensions, panel.width - 36.f, 0.62f), {panel.x + 18.f, dy}, small, p.muted, 0.62f);
    dy += 22.f;
    ren.drawText(dossier::ellipsize(small, in.attribution, panel.width - 36.f, 0.58f), {panel.x + 18.f, dy}, small, p.muted, 0.58f);

    out.restore = {panel.x + 18.f, panel.bottom() - 62.f, panel.width - 36.f, 46.f};
    out.previewBtn = {panel.x + 18.f, out.restore.y - 56.f, panel.width - 36.f, 46.f};
    out.apply = {panel.x + 18.f, out.previewBtn.y - 70.f, panel.width - 36.f, 56.f};
    button(ren, font, p, out.apply, in.applyPending ? in.pendingLabel : in.applyLabel, ButtonStyle::Primary,
           in.panelFocus == 0, in.applyEnabled && !in.applyPending);
    button(ren, font, p, out.previewBtn, in.previewLabel, ButtonStyle::Secondary, in.panelFocus == 1, in.applyEnabled);
    button(ren, font, p, out.restore, in.restoreLabel, ButtonStyle::Secondary, in.panelFocus == 2, in.restoreEnabled);
    return out;
}

// --------------------------------------------------------- Active artwork --

template <class TexT>
struct ArtworkInput {
    nxui::Rect panel{0.f, 0.f, 1280.f, 720.f};
    float opacity = 1.f;
    nxui::Color cursor{0.30f, 0.52f, 1.f, 1.f}, border{1.f, 1.f, 1.f, 0.4f};
    const TexT* hero = nullptr;
    std::string heading, gameTitle;
    std::string coverTitle, backgroundTitle, defaultLabel, customLabel, noPreview;
    const TexT* cover = nullptr;       // what is on the card now
    const TexT* background = nullptr;  // custom background only
    bool coverCustom = false, backgroundCustom = false;
    std::string changeCover, restoreCover, changeBackground, restoreBackground;
    int focus = 0;                     // 0..3 as the labels above
};

struct ArtworkOutput {
    nxui::Rect buttons[4]{};
    nxui::Rect coverCard{}, backgroundCard{};
};

template <class Ren, class FontT, class TexT>
ArtworkOutput paintArtwork(Ren& ren, FontT* font, FontT* small, const ArtworkInput<TexT>& in) {
    ArtworkOutput out;
    const Palette p = palette(in.opacity, in.cursor, in.border);
    backdrop(ren, in.panel, in.hero, in.opacity);
    const float x = in.panel.x + 48.f;
    header(ren, font, small, p, in.heading, in.gameTitle, x, in.panel.y + 32.f, 900.f);

    const float top = in.panel.y + 126.f;
    out.coverCard = {x, top, 380.f, 520.f};
    out.backgroundCard = {x + 404.f, top, in.panel.right() - (x + 404.f) - 48.f, 520.f};
    const bool custom[2] = {in.coverCustom, in.backgroundCustom};
    const nxui::Rect cards[2] = {out.coverCard, out.backgroundCard};
    const std::string titles[2] = {in.coverTitle, in.backgroundTitle};
    const TexT* tex[2] = {in.cover, in.background};
    const std::string change[2] = {in.changeCover, in.changeBackground};
    const std::string restore[2] = {in.restoreCover, in.restoreBackground};
    for (int s = 0; s < 2; ++s) {
        const nxui::Rect& c = cards[s];
        surface(ren, p, c);
        ren.drawText(dossier::ellipsize(font, titles[s], c.width - 190.f, 0.8f), {c.x + 18.f, c.y + 16.f}, font, p.primary, 0.8f);
        const std::string status = custom[s] ? in.customLabel : in.defaultLabel;
        const float bw = small->measure(status).x * 0.62f + 20.f;
        badge(ren, small, p, status, c.right() - 18.f - bw, c.y + 18.f, custom[s] ? p.good : p.secondary);
        const nxui::Rect pv{c.x + 18.f, c.y + 62.f, c.width - 36.f, 320.f};
        ren.drawRoundedRect(pv, nxui::Color(0.f, 0.02f, 0.035f, 0.82f * in.opacity), 12.f);
        if (tex[s]) {
            const dossier::Box b = dossier::fitInside(static_cast<float>(tex[s]->width()), static_cast<float>(tex[s]->height()),
                                                      {pv.x + 6.f, pv.y + 6.f, pv.width - 12.f, pv.height - 12.f});
            ren.drawTextureSubRounded(tex[s], nxui::Rect{0.f, 0.f, static_cast<float>(tex[s]->width()), static_cast<float>(tex[s]->height())},
                                      nxui::Rect{b.x, b.y, b.w, b.h}, 10.f, nxui::Color::white().withAlpha(in.opacity));
        } else {
            const float tw = small->measure(in.noPreview).x * 0.7f;
            ren.drawText(in.noPreview, {pv.x + (pv.width - tw) * 0.5f, pv.y + pv.height * 0.5f - 8.f}, small, p.muted, 0.7f);
        }
        out.buttons[s * 2] = {c.x + 18.f, c.y + 398.f, c.width - 36.f, 46.f};
        out.buttons[s * 2 + 1] = {c.x + 18.f, c.y + 454.f, c.width - 36.f, 46.f};
        button(ren, font, p, out.buttons[s * 2], change[s], ButtonStyle::Primary, in.focus == s * 2, true);
        if (custom[s])
            button(ren, font, p, out.buttons[s * 2 + 1], restore[s], ButtonStyle::Secondary, in.focus == s * 2 + 1, true);
    }
    return out;
}

} // namespace childpaint
