#pragma once

#include "effect/effect_order.hpp"
#include "frame_timer.hpp"

#include <vstgui/lib/cview.h>
#include <vstgui/lib/cviewcontainer.h>
#include <vstgui/lib/vstguifwd.h>

#include <array>
#include <functional>

namespace source_dsp
{

struct Theme;

// The effects from first to last, which can be dragged into another order. It goes inside of a `SmoothScrollView`.
class EffectsList final : public VSTGUI::CViewContainer
{
public:
    // Calls `on_change` with the new order when a row is dropped, or when Ctrl+click resets it. It gets a copy, since saving the order calls
    // `set_order` along the way.
    EffectsList(const Theme &theme, std::function<void(EffectOrder)> on_change);

    // The layout has to add a row for each `EffectStep` first, in the same order.
    void find_rows();

    // Does nothing during a drag.
    void set_order(const EffectOrder &order);

    void onMouseDownEvent(VSTGUI::MouseDownEvent &event) override;
    void onMouseMoveEvent(VSTGUI::MouseMoveEvent &event) override;
    void onMouseUpEvent(VSTGUI::MouseUpEvent &event) override;
    void onMouseCancelEvent(VSTGUI::MouseCancelEvent &event) override;
    bool removed(VSTGUI::CView *parent) override;

private:
    void start_drag(VSTGUI::CView *row, double y);

    // Moves the dragged row to the mouse, and makes room for it.
    void drag();

    void stop_drag();

    // Scrolls while the mouse is close to the top or bottom.
    void scroll(double seconds);

    void place_rows();

    const Theme                     &m_theme;
    std::function<void(EffectOrder)> m_on_change{};

    // In the order of `EffectStep`.
    std::array<VSTGUI::CView *, EFFECT_STEP_COUNT> m_rows{};

    EffectOrder m_order = DEFAULT_EFFECT_ORDER;
    FrameTimer  m_timer;

    VSTGUI::CView *m_dragged{};
    EffectOrder    m_order_before{};

    // From the top of the row to the mouse.
    double m_grab_offset{};

    // From the top of the part that's scrolled into view.
    double m_mouse_y{};
};

} // namespace source_dsp
