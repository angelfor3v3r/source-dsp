#include "drag_list.hpp"

#include "smooth_scroll_view.hpp"
#include "steam_controls.hpp"
#include "theme.hpp"

#include <vstgui/lib/cdrawdefs.h>
#include <vstgui/lib/cframe.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/cviewcontainer.h>
#include <vstgui/lib/events.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <numeric>
#include <utility>
#include <vector>

namespace source_dsp
{

namespace
{

// The handle is in this corner of each row.
constexpr auto HANDLE_WIDTH  = 24.0;
constexpr auto HANDLE_BOTTOM = 36.0;

// How close to the edge the mouse has to be to scroll, and how far that goes in a second at the edge, both in pixels.
constexpr auto SCROLL_EDGE  = 30.0;
constexpr auto SCROLL_SPEED = 500.0;

} // namespace

DragList::DragList(const Theme &theme, std::function<void(Order)> on_change) :
    CViewContainer{{}}, m_theme{theme}, m_on_change{std::move(on_change)}, m_timer{[this](double seconds) { scroll(seconds); }}
{}

void DragList::find_rows()
{
    m_rows.clear();
    for (std::uint32_t i{}; i < getNbViews(); ++i)
    {
        m_rows.emplace_back(getView(i));
    }

    m_order.resize(m_rows.size());
    std::iota(m_order.begin(), m_order.end(), std::size_t{});
    place_rows();
}

void DragList::set_order(const Order &order)
{
    // During a drag, `m_order` already has the dragged row in its new place.
    bool is_dragging = m_dragged != nullptr;
    if (order.size() != m_rows.size() || order == (is_dragging ? m_order_before : m_order))
    {
        return;
    }

    m_order = order;
    is_dragging ? stop_drag() : place_rows();
}

void DragList::onMouseDownEvent(VSTGUI::MouseDownEvent &event)
{
    auto position = event.mousePosition - getViewSize().getTopLeft();
    auto row      = std::ranges::find_if(m_rows, [&](VSTGUI::CView *view) { return view->getViewSize().pointInside(position); });
    bool is_handle =
        row != m_rows.end() && position.x < HANDLE_WIDTH && position.y - (*row)->getViewSize().top < HANDLE_BOTTOM && event.buttonState.isLeft();
    if (!is_handle || m_is_locked)
    {
        CViewContainer::onMouseDownEvent(event);

        return;
    }

    event.consumed = true;
    if (event.modifiers.is(VSTGUI::ModifierKey::Control))
    {
        // Ctrl+click puts it back in its own slot, like it resets a control.
        auto slot  = row - m_rows.begin();
        auto order = m_order;
        std::erase(order, (std::size_t)slot);
        order.insert(order.begin() + slot, (std::size_t)slot);
        set_order(order);
        m_on_change(m_order);
        event.ignoreFollowUpMoveAndUpEvents(true);

        return;
    }

    start_drag(*row, position.y);
}

void DragList::onMouseMoveEvent(VSTGUI::MouseMoveEvent &event)
{
    if (m_dragged == nullptr)
    {
        CViewContainer::onMouseMoveEvent(event);

        return;
    }

    m_mouse_y = event.mousePosition.y - getViewSize().top - find_scroll_view(*this)->position();
    drag();
    event.consumed = true;
}

void DragList::onMouseUpEvent(VSTGUI::MouseUpEvent &event)
{
    if (m_dragged == nullptr)
    {
        CViewContainer::onMouseUpEvent(event);

        return;
    }

    stop_drag();
    if (m_order != m_order_before)
    {
        m_on_change(m_order);
    }

    event.consumed = true;
}

void DragList::onMouseCancelEvent(VSTGUI::MouseCancelEvent &event)
{
    if (m_dragged == nullptr)
    {
        CViewContainer::onMouseCancelEvent(event);

        return;
    }

    m_order = m_order_before;
    stop_drag();
    event.consumed = true;
}

bool DragList::removed(VSTGUI::CView *parent)
{
    m_timer.stop();

    return CViewContainer::removed(parent);
}

void DragList::start_drag(VSTGUI::CView *row, double y)
{
    // The box for typing a value is its own window, which wouldn't move along.
    getFrame()->setFocusView(nullptr);

    m_dragged      = row;
    m_order_before = m_order;
    m_grab_offset  = y - row->getViewSize().top;
    m_mouse_y      = y - find_scroll_view(*this)->position();

    // Draw it on top of the others.
    changeViewZOrder(row, getNbViews() - 1);
    auto *container = row->asViewContainer();
    container->setBackgroundColor(m_theme.menu_background);
    container->setBackgroundColorDrawStyle(VSTGUI::kDrawFilled);
    container->setTransparency(false);

    m_timer.start();
    invalid();
}

void DragList::drag()
{
    double total = FIRST_TOP;
    for (auto &&row : m_rows)
    {
        total += row->getHeight();
    }

    auto top  = std::clamp(m_mouse_y + find_scroll_view(*this)->position() - m_grab_offset, FIRST_TOP, total - m_dragged->getHeight());
    auto size = m_dragged->getViewSize();
    size.moveTo(size.left, top);
    place_view(m_dragged, size);

    // Stack the others without the dragged row. It goes after each one whose middle is above its top. This only depends on where the mouse is, so
    // rows of different heights can't make it jump back and forth.
    auto dragged = (std::size_t)(std::ranges::find(m_rows, m_dragged) - m_rows.begin());
    auto others  = m_order;
    auto end     = std::ranges::remove(others, dragged).begin();
    auto place   = others.begin();
    for (auto other_top = FIRST_TOP; place != end; ++place)
    {
        auto height = m_rows[*place]->getHeight();
        if (other_top + height / 2.0 >= top)
        {
            break;
        }

        other_top += height;
    }

    std::move_backward(place, end, others.end());
    *place  = dragged;
    m_order = std::move(others);
    place_rows();
}

void DragList::stop_drag()
{
    m_timer.stop();
    m_dragged->setTransparency(true);
    m_dragged = nullptr;
    place_rows();
}

void DragList::scroll(double seconds)
{
    auto *view     = find_scroll_view(*this);
    auto  distance = m_mouse_y < SCROLL_EDGE                     ? m_mouse_y - SCROLL_EDGE
                   : m_mouse_y > view->getHeight() - SCROLL_EDGE ? m_mouse_y - (view->getHeight() - SCROLL_EDGE)
                                                                 : 0.0;
    if (distance != 0.0)
    {
        view->scroll_by(std::clamp(distance / SCROLL_EDGE, -1.0, 1.0) * SCROLL_SPEED * seconds);
        drag();
    }
}

void DragList::place_rows()
{
    auto top = FIRST_TOP;
    for (std::size_t i{}; i < m_order.size(); ++i)
    {
        auto *row = m_rows[m_order[i]];
        if (row != m_dragged)
        {
            auto size = row->getViewSize();
            size.moveTo(size.left, top);
            place_view(row, size);
        }

        // Tab goes through the views in this order.
        if (m_dragged == nullptr)
        {
            changeViewZOrder(row, (std::uint32_t)i);
        }

        top += row->getHeight();
    }

    invalid();
}

} // namespace source_dsp
