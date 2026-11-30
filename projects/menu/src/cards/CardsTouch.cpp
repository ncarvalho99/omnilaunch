#include "cards/CardsTouch.hpp"
#include <algorithm>
#include <cmath>

namespace cards::touch {

namespace {
bool inCircle(float x, float y, float cx, float cy, float r) {
    return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
}
constexpr float kRowTop = 100.f, kRowBottom = 490.f, kTopBarBottom = 95.f;
} // namespace

Result hitTest(float x, float y, const Context& ctx) {
    namespace L = cards::layout;
    Result none;
    if (y < kTopBarBottom) {
        const float cy = L::kTopY;
        if (inCircle(x, y, L::kMenuX, cy, 40.f)) return {Act::TopButton, kMenu};
        if (inCircle(x, y, L::kDiscordX, cy, 40.f)) return {Act::TopButton, kDiscord};
        if (inCircle(x, y, L::kSortX, cy, 40.f)) return {Act::TopButton, kSort};
        if (ctx.userHit.contains(x, y)) return {Act::TopButton, kUser};
        if (ctx.showPlayers && ctx.playersHit.contains(x, y)) return {Act::TopButton, kNextendo};
        if (inCircle(x, y, L::kBellX, cy, 32.f)) return {Act::TopButton, kBell};
        if (inCircle(x, y, L::kMusicX, cy, 40.f)) return {Act::TopButton, kMusic};
        if (inCircle(x, y, L::kPowerX, cy, 40.f)) return {Act::TopButton, kPower};
        if (inCircle(x, y, L::kGearX, cy, 40.f)) return {Act::TopButton, kSettings};
        return none;
    }
    if (y >= kRowTop && y <= kRowBottom) {
        nxui::Rect selectedRect;
        float selectedAmount = 0.f;
        // The selected card is drawn last and therefore wins overlapping hits.
        if (ctx.selected >= 0 && ctx.selected < ctx.count &&
            L::cardRect(ctx.selected, ctx.scroll, selectedRect, selectedAmount) &&
            selectedRect.contains(x, y))
            return {Act::ActivateCard, ctx.selected};
        // Other cards are painted in increasing order, so test topmost first.
        for (int i = ctx.count - 1; i >= 0; --i) {
            if (i == ctx.selected) continue;
            nxui::Rect r;
            float chosen = 0.f;
            if (L::cardRect(i, ctx.scroll, r, chosen) && r.contains(x, y))
                return {Act::SelectCard, i};
        }
        return none;
    }
    if (L::kPanel.contains(x, y)) {
        const float by = L::kPanel.bottom() - 97.f, cy = by + 38.5f;
        if (ctx.panelButtonEnabled &&
            inCircle(x, y, L::kPanel.right() - 22.f - 38.5f, cy, 40.f))
            return {Act::PanelButton, 2};
        if (ctx.count > 0) {
            const nxui::Rect play{L::kPanel.x + 18.f, by, 262.f, 77.f};
            if (play.contains(x, y)) return {Act::PanelPlay, 0};
            if (inCircle(x, y, play.right() + 46.f, cy, 40.f)) return {Act::PanelDots, 1};
        }
    }
    return none;
}

void Gesture::cancel() {
    m_armed = false;
    m_dragging = false;
    m_onRow = false;
    m_tapCancelled = false;
    m_downHit = {};
}

Result Gesture::update(const Pointer& p, const Context& ctx) {
    if (!ctx.interactive) {
        cancel();
        return {};
    }
    if (p.down) {
        m_armed = true;
        m_dragging = false;
        m_tapCancelled = false;
        m_startSelected = ctx.selected;
        m_onRow = p.startY >= kRowTop && p.startY <= kRowBottom;
        m_downHit = hitTest(p.startX, p.startY, ctx);
    }
    if (!m_armed) return {};  // a touch that began under an overlay is none of ours
    const float travelX = p.x - p.startX, travelY = p.y - p.startY;
    if (travelX * travelX + travelY * travelY > kTapSlop * kTapSlop)
        m_tapCancelled = true;
    if (p.touching && !p.up) {
        if (m_onRow && ctx.count > 0) {
            const float dx = p.x - p.startX;
            if (!m_dragging && std::fabs(dx) > kDragSlop) m_dragging = true;
            if (m_dragging) {
                const int idx = std::clamp(
                    static_cast<int>(std::lround(static_cast<float>(m_startSelected) - dx / cards::layout::kCardPitch)),
                    0, ctx.count - 1);
                if (idx != ctx.selected) return {Act::DragSelect, idx};
            }
        }
        return {};
    }
    if (!p.up) return {};

    m_armed = false;
    const bool wasDragging = m_dragging;
    m_dragging = false;
    if (wasDragging || m_tapCancelled) return {};
    // The selected title may change while a finger is down (controller input,
    // catalogue update, or another event). Never activate the replacement.
    if ((m_downHit.act == Act::ActivateCard || m_downHit.act == Act::PanelPlay ||
         m_downHit.act == Act::PanelDots) && ctx.selected != m_startSelected)
        return {};
    const float dx = p.x - p.startX, dy = p.y - p.startY;
    if (dx * dx + dy * dy > kTapSlop * kTapSlop) return {};
    const Result up = hitTest(p.x, p.y, ctx);
    if (up.act == Act::None || m_downHit.act == Act::None) return {};
    // Same control pressed and released (a card may flip Select<->Activate when
    // the selection moved between press and release: compare the card only).
    if (up.index != m_downHit.index) return {};
    const bool bothCards = (up.act == Act::SelectCard || up.act == Act::ActivateCard) &&
                           (m_downHit.act == Act::SelectCard || m_downHit.act == Act::ActivateCard);
    if (!bothCards && up.act != m_downHit.act) return {};
    // The decision is made against the state at PRESS time: a card that was
    // already selected when touched launches, one that was not only selects.
    if (bothCards) return {m_downHit.act, up.index};
    return up;
}

} // namespace cards::touch