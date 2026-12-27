#include "smooth_scroll_view.hpp"

#include "steam_controls.hpp"
#include "theme.hpp"

#include <vstgui/lib/cframe.h>
#include <vstgui/lib/cgraphicstransform.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/controls/ctextedit.h>
#include <vstgui/lib/crect.h>
#include <vstgui/lib/cscrollview.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/cviewcontainer.h>
#include <vstgui/lib/events.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace source_dsp
{

namespace
{

// How far one notch of the wheel goes, in pixels.
constexpr auto WHEEL_STEP = 80.0;

// How long it takes to cover most of the distance, in seconds.
constexpr auto GLIDE_TIME = 0.06;

// A pause this long ends a scroll.
constexpr auto SCROLL_PAUSE = std::chrono::milliseconds{500};

} // namespace

SmoothScrollView::SmoothScrollView(const Theme &theme) : CScrollView{{}, {}, 0}, m_theme{theme}, m_timer{[this](double seconds) { glide(seconds); }}
{}

void SmoothScrollView::scroll_by(double distance)
{
    m_timer.stop();
    scroll_to(m_exact_position + distance);
}

void SmoothScrollView::set_content_height(double height)
{
    m_timer.stop();
    setContainerSize({0.0, 0.0, getContainerSize().getWidth(), height});
    if (m_scroll_bar != nullptr)
    {
        // VSTGUI lays out its own views again for the new size, and it has no place for this one.
        m_scroll_bar->setViewSize(scroll_bar_area());
        m_scroll_bar->setMouseableArea(scroll_bar_area());
    }

    scroll_to(0.0);
}

void SmoothScrollView::onMouseWheelEvent(VSTGUI::MouseWheelEvent &event)
{
    // A slider under the mouse gets the wheel first. During a scroll, it doesn't, since a slider that moves under the mouse would change.
    auto now = Clock::now();
    if (now - m_last_scroll > SCROLL_PAUSE)
    {
        CViewContainer::onMouseWheelEvent(event);
        if (event.consumed)
        {
            return;
        }
    }

    event.consumed = true;
    if (event.deltaY == 0.0)
    {
        return;
    }

    m_last_scroll = now;
    close_text_box();
    if (!m_timer.is_running())
    {
        m_target = m_exact_position;
        m_timer.start();
    }

    m_target = std::clamp(m_target - event.deltaY * WHEEL_STEP, 0.0, furthest());
}

// VSTGUI's scrollbar reports here whenever the view scrolls, for example to show a control that was tabbed to.
void SmoothScrollView::valueChanged(VSTGUI::CControl *control)
{
    CScrollView::valueChanged(control);
    auto offset = getScrollOffset().y;
    if (std::round(m_position) != offset)
    {
        m_exact_position = offset;
        m_position       = to_whole_pixel(offset);
    }

    place_content();
}

bool SmoothScrollView::attached(VSTGUI::CView *parent)
{
    bool is_attached = CScrollView::attached(parent);
    if (m_scroll_bar == nullptr)
    {
        // VSTGUI can't scroll without its own scrollbar, so this one covers it.
        m_scroll_bar = new SteamScrollBar{
            m_theme,
            scroll_bar_area(),
            [this](double position)
            {
                close_text_box();
                m_timer.stop();
                scroll_to(position);
            }
        };
        CViewContainer::addView(m_scroll_bar, nullptr);
        place_content();
    }

    return is_attached;
}

bool SmoothScrollView::removed(VSTGUI::CView *parent)
{
    m_timer.stop();

    return CScrollView::removed(parent);
}

double SmoothScrollView::furthest() const
{
    return std::max(getContainerSize().getHeight() - getHeight(), 0.0);
}

VSTGUI::CRect SmoothScrollView::scroll_bar_area() const
{
    return {getWidth() - SteamScrollBar::WIDTH, 0.0, getWidth(), getHeight()};
}

// The box for typing a value is its own window, which wouldn't move along.
void SmoothScrollView::close_text_box()
{
    if (dynamic_cast<VSTGUI::CTextEdit *>(getFrame()->getFocusView()) != nullptr)
    {
        getFrame()->setFocusView(nullptr);
    }
}

void SmoothScrollView::glide(double seconds)
{
    auto position = std::lerp(m_target, m_exact_position, std::exp(-seconds / GLIDE_TIME));
    if (std::abs(m_target - position) < 0.5)
    {
        position = m_target;
        m_timer.stop();
    }

    scroll_to(position);
}

void SmoothScrollView::scroll_to(double position)
{
    m_exact_position = std::clamp(position, 0.0, furthest());
    m_position       = to_whole_pixel(m_exact_position);
    setScrollOffset({getScrollOffset().x, std::round(m_position)});
    place_content();
}

double SmoothScrollView::to_whole_pixel(double position) const
{
    auto scale = getGlobalTransform().m11;

    return std::round(position * scale) / scale;
}

// VSTGUI rounds the offset before scaling it, which can end between two pixels on the screen. Move the content the rest of the way.
void SmoothScrollView::place_content()
{
    auto *content = getView(0);
    if (m_scroll_bar == nullptr || content == nullptr)
    {
        return;
    }

    content->asViewContainer()->setTransform(VSTGUI::CGraphicsTransform{}.translate(0.0, getScrollOffset().y - m_position));
    m_scroll_bar->set_position(m_position, furthest());
    invalid();
}

SmoothScrollView *find_scroll_view(const VSTGUI::CView &view)
{
    auto *parent = view.getParentView();
    while (parent != nullptr && dynamic_cast<SmoothScrollView *>(parent) == nullptr)
    {
        parent = parent->getParentView();
    }

    return (SmoothScrollView *)parent;
}

} // namespace source_dsp
