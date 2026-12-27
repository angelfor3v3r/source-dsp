#pragma once

#include "frame_timer.hpp"
#include "steam_controls.hpp"

#include <vstgui/lib/crect.h>
#include <vstgui/lib/cscrollview.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/vstguifwd.h>

#include <chrono>

namespace source_dsp
{

struct Theme;

// A scroll view that glides to where the mouse wheel sends it, with the theme's scrollbar. Its content is a single container.
class SmoothScrollView final : public VSTGUI::CScrollView
{
public:
    // The layout sets the size and style.
    explicit SmoothScrollView(const Theme &theme);

    // How far down it's scrolled, in pixels.
    auto position() const noexcept { return m_position; }

    void scroll_by(double distance);

    // For content that changes. This goes back to the top.
    void set_content_height(double height);

    void onMouseWheelEvent(VSTGUI::MouseWheelEvent &event) override;
    void valueChanged(VSTGUI::CControl *control) override;
    bool attached(VSTGUI::CView *parent) override;
    bool removed(VSTGUI::CView *parent) override;

private:
    using Clock = std::chrono::steady_clock;

    VSTGUI::CRect scroll_bar_area() const;

    double furthest() const;
    double to_whole_pixel(double position) const;
    void   close_text_box();
    void   glide(double seconds);
    void   scroll_to(double position);
    void   place_content();

    const Theme      &m_theme;
    FrameTimer        m_timer;
    SteamScrollBar   *m_scroll_bar{};
    Clock::time_point m_last_scroll{};

    // Before rounding, so that slow scrolling adds up.
    double m_exact_position{};

    double m_position{};
    double m_target{};
};

// Returns the scroll view that this view is in, or `nullptr` if there isn't one.
SmoothScrollView *find_scroll_view(const VSTGUI::CView &view);

} // namespace source_dsp
