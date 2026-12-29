#pragma once

#include "frame_timer.hpp"

#include <vstgui/lib/cview.h>
#include <vstgui/lib/cviewcontainer.h>
#include <vstgui/lib/vstguifwd.h>

#include <cstddef>
#include <functional>
#include <vector>

namespace source_dsp
{

struct Theme;

// Rows that can be dragged into another order by their handles. It goes inside of a `SmoothScrollView`.
class DragList final : public VSTGUI::CViewContainer
{
public:
    // Where the first row starts. Every row starts with a divider, and this hides that one.
    static constexpr auto FIRST_TOP = -4.0;

    // Which row comes first, second and so on.
    using Order = std::vector<std::size_t>;

    // Calls `on_change` with the new order when a row is dropped, or when Ctrl+click puts one back in its slot. It gets a copy, since saving the
    // order calls `set_order` along the way.
    DragList(const Theme &theme, std::function<void(Order)> on_change);

    // Call this once all the rows are in here, in their default order.
    void find_rows();

    // Every row has to be in there once. A new order cancels a drag. Does nothing before `find_rows`.
    void set_order(const Order &order);

    void set_locked(bool is_locked) noexcept { m_is_locked = is_locked; }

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

    const Theme               &m_theme;
    std::function<void(Order)> m_on_change{};

    // In their default order.
    std::vector<VSTGUI::CView *> m_rows{};

    Order      m_order{};
    bool       m_is_locked{};
    FrameTimer m_timer;

    VSTGUI::CView *m_dragged{};
    Order          m_order_before{};

    // From the top of the row to the mouse.
    double m_grab_offset{};

    // From the top of the part that's scrolled into view.
    double m_mouse_y{};
};

} // namespace source_dsp
