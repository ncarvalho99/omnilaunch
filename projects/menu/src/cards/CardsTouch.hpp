#pragma once
// Touch for the Cards HOME main surface (card row, top bar, panel), C-IN-4.
// Pure logic: no libnx, no GPU. The activity adapts nxui::Input into Pointer.
#include "cards/CardsLayout.hpp"
#include <nxui/core/Types.hpp>

namespace cards::touch {

/// One frame of pointer state, copied from nxui::Input by the activity.
struct Pointer {
    bool down = false;      // first frame of a touch
    bool up = false;        // frame the touch ended
    bool touching = false;
    float x = 0.f, y = 0.f;
    float startX = 0.f, startY = 0.f;
};

/// What the screen currently shows; everything the hit test needs.
struct Context {
    int count = 0;              // cards on the page
    int selected = 0;
    float scroll = 0.f;         // row position in cards (animated)
    bool panelButtonEnabled = false;
    bool interactive = true;    // false while the page slides in or the row is moving
    bool showPlayers = false;   // Nextendo pill entry is drawn
    nxui::Rect userHit;         // pill avatar, from the last drawTopBar
    nxui::Rect playersHit;      // pill players count, from the last drawTopBar
};

enum class Act { None, SelectCard, ActivateCard, TopButton, PanelPlay, PanelDots, PanelButton, DragSelect };

struct Result {
    Act act = Act::None;
    int index = -1;  // card index, TopButton ordinal, or drag target card
};

/// Top bar ordinals match cards::TopButton (Menu, Discord, Sort, User,
/// Nextendo, Bell, Music, Power, Settings); the activity static_asserts it.
enum TopSlot { kMenu = 0, kDiscord, kSort, kUser, kNextendo, kBell, kMusic, kPower, kSettings };

/// Pure hit test: which control is under (x, y). `index` is -1 for no hit.
Result hitTest(float x, float y, const Context& ctx);

class Gesture {
public:
    static constexpr float kDragSlop = 14.f;  // horizontal travel that turns a tap into a drag
    static constexpr float kTapSlop = 20.f;   // any travel beyond this cancels the tap

    /// Feed one frame. A tap is reported on release, only when the press and the
    /// release land on the same control; a drag over the row reports each card
    /// the finger passes and never ends in a tap.
    Result update(const Pointer& p, const Context& ctx);
    void cancel();
    bool dragging() const { return m_dragging; }

private:
    bool m_armed = false;
    bool m_dragging = false;
    bool m_onRow = false;
    bool m_tapCancelled = false;
    int m_startSelected = 0;
    Result m_downHit;
};

} // namespace cards::touch