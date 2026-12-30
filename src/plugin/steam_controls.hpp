#pragma once

#include <vstgui/lib/cbuttonstate.h>
#include <vstgui/lib/ccolor.h>
#include <vstgui/lib/cfont.h>
#include <vstgui/lib/controls/ctextlabel.h>
#include <vstgui/lib/cpoint.h>
#include <vstgui/lib/crect.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/cviewcontainer.h>
#include <vstgui/lib/cvstguitimer.h>
#include <vstgui/lib/vstguibase.h>
#include <vstgui/lib/vstguifwd.h>

#include <cstdint>
#include <functional>
#include <string_view>

namespace source_dsp
{

struct Theme;

// A control that's dimmed and locked while its effect is off. It still notices the mouse, so its tooltip works.
class SteamControl
{
public:
    virtual ~SteamControl() = default;

    virtual bool is_enabled() const           = 0;
    virtual void set_enabled(bool is_enabled) = 0;
};

// Dims and locks a view, or everything inside of it.
void set_enabled(VSTGUI::CView *view, bool is_enabled);

// Moves and resizes a view, along with the part of it that notices the mouse.
void place_view(VSTGUI::CView *view, const VSTGUI::CRect &size);

// Calls `action` once, later. Keep the timer, since `action` never runs if it's gone by then.
VSTGUI::SharedPointer<VSTGUI::CVSTGUITimer> run_later(std::uint32_t milliseconds, std::function<void()> action);

// The font for all of the editor's text.
VSTGUI::SharedPointer<VSTGUI::CFontDesc> create_text_font();

// Creates the control for a `custom-view-name` in the layout, or returns `nullptr` when it isn't one of these.
VSTGUI::CView *create_steam_control(std::string_view name, const Theme &theme);

// Creates one of those from code. `T` has to be the class that VSTGUI has for it, such as `CTextButton` for `SteamButton`.
template <class T>
T *add_steam_control(VSTGUI::CViewContainer &container, const Theme &theme, std::string_view name, const VSTGUI::CRect &size)
{
    T *control = (T *)create_steam_control(name, theme);
    place_view(control, size);
    container.addView(control);

    return control;
}

VSTGUI::CTextLabel *
add_steam_label(VSTGUI::CViewContainer &container, const Theme &theme, std::string_view text, const VSTGUI::CRect &size, const VSTGUI::CColor &color);

// A drop-down with this attribute shows its text instead of the selected item's.
constexpr VSTGUI::CViewAttributeID DROP_DOWN_TEXT_ATTRIBUTE = 'sdtx';

// Marks a control without a parameter tag that Ctrl+click still resets.
constexpr VSTGUI::CViewAttributeID RESET_ATTRIBUTE = 'rset';

// The scrollbar with square arrow buttons. Positions are in pixels.
class SteamScrollBar final : public VSTGUI::CView
{
public:
    static constexpr VSTGUI::CCoord WIDTH = 17.0;

    // Calls `on_scroll` with the new position.
    SteamScrollBar(const Theme &theme, const VSTGUI::CRect &size, std::function<void(double)> on_scroll);

    void set_position(double position, double furthest);

    void                      draw(VSTGUI::CDrawContext *context) override;
    VSTGUI::CMouseEventResult onMouseDown(VSTGUI::CPoint &where, const VSTGUI::CButtonState &buttons) override;
    VSTGUI::CMouseEventResult onMouseMoved(VSTGUI::CPoint &where, const VSTGUI::CButtonState &buttons) override;
    VSTGUI::CMouseEventResult onMouseUp(VSTGUI::CPoint &where, const VSTGUI::CButtonState &buttons) override;
    VSTGUI::CMouseEventResult onMouseCancel() override;
    bool                      removed(VSTGUI::CView *parent) override;

private:
    enum class Part : std::uint8_t
    {
        None = 0,
        Up,
        Down,
        Handle,
    };

    VSTGUI::CRect up_button() const;
    VSTGUI::CRect down_button() const;
    VSTGUI::CRect track() const;

    // As tall as the part of the content that's visible.
    VSTGUI::CRect handle() const;

    void scroll_by(double distance);
    void release();

    const Theme                                &m_theme;
    std::function<void(double)>                 m_on_scroll{};
    VSTGUI::SharedPointer<VSTGUI::CFontDesc>    m_symbol_font{};
    VSTGUI::SharedPointer<VSTGUI::CVSTGUITimer> m_timer{};
    Part                                        m_pressed{};
    double                                      m_position{};
    double                                      m_furthest{};
    double                                      m_grab_offset{};
};

} // namespace source_dsp
