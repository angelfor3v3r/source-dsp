#include "steam_controls.hpp"

#include "theme.hpp"

#include <vstgui/lib/cbuttonstate.h>
#include <vstgui/lib/ccolor.h>
#include <vstgui/lib/cdrawcontext.h>
#include <vstgui/lib/cdrawdefs.h>
#include <vstgui/lib/cfont.h>
#include <vstgui/lib/cframe.h>
#include <vstgui/lib/cgraphicspath.h>
#include <vstgui/lib/cgraphicstransform.h>
#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/coptionmenu.h>
#include <vstgui/lib/controls/cslider.h>
#include <vstgui/lib/controls/ctextedit.h>
#include <vstgui/lib/controls/ctextlabel.h>
#include <vstgui/lib/cpoint.h>
#include <vstgui/lib/crect.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/cviewcontainer.h>
#include <vstgui/lib/cvstguitimer.h>
#include <vstgui/lib/events.h>
#include <vstgui/lib/vstguibase.h>
#include <vstgui/lib/vstguifwd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace source_dsp
{

namespace
{

// One side of a border. Both ends can be cut short, which decides which side gets the corner.
struct BorderLine
{
    bool         is_light{};
    std::int32_t start{};
    std::int32_t end{};
};

struct BorderStyle
{
    BorderLine left{};
    BorderLine top{};
    BorderLine right{};
    BorderLine bottom{};
};

// Both themes share these.
constexpr BorderStyle RAISED{
    .left   = {.is_light = true, .start = 0, .end = 1},
    .top    = {.is_light = true, .start = 0, .end = 1},
    .right  = {.is_light = false, .start = 0, .end = 0},
    .bottom = {.is_light = false, .start = 0, .end = 0}
};
constexpr BorderStyle INSET{
    .left   = {.is_light = false, .start = 0, .end = 1},
    .top    = {.is_light = false, .start = 0, .end = 0},
    .right  = {.is_light = true, .start = 1, .end = 0},
    .bottom = {.is_light = true, .start = 0, .end = 0}
};
constexpr BorderStyle SCROLL_BUTTON{
    .left   = {.is_light = true, .start = 0, .end = 1},
    .top    = {.is_light = true, .start = 0, .end = 0},
    .right  = {.is_light = false, .start = 1, .end = 0},
    .bottom = {.is_light = false, .start = 0, .end = 0}
};

// Symbols in Windows' Marlett font, which has them in the private use area.
constexpr auto CHECK_MARK      = "\xEF\x81\xA2"; // b
constexpr auto CHECK_BOX_DARK  = "\xEF\x81\xA5"; // e
constexpr auto CHECK_BOX_LIGHT = "\xEF\x81\xA6"; // f
constexpr auto CHECK_BOX_FILL  = "\xEF\x81\xA7"; // g
constexpr auto ARROW_UP        = "\xEF\x81\xB4"; // t
constexpr auto ARROW_DOWN      = "\xEF\x81\xB5"; // u
constexpr auto SYMBOL_SIZE     = 14.0;

// Where the text starts on buttons and tabs.
constexpr auto BUTTON_TEXT_INSET = 6.0;

auto create_symbol_font()
{
    return VSTGUI::makeOwned<VSTGUI::CFontDesc>("Marlett", SYMBOL_SIZE);
}

// How thick a line is. It's always whole pixels on the screen, even when Windows scales the window by 125%.
auto line_width(VSTGUI::CDrawContext *context)
{
    auto scale = context->getCurrentTransform().m11;

    return std::max(std::round(scale), 1.0) / scale;
}

// Moves the edges to whole pixels on the screen. Half pixels go inward, since anything past the edge of a view is cut off.
auto snap(VSTGUI::CDrawContext *context, VSTGUI::CRect area)
{
    auto &transform = context->getCurrentTransform();
    transform.transform(area);
    area.left   = std::round(area.left + 0.01);
    area.top    = std::round(area.top + 0.01);
    area.right  = std::round(area.right - 0.01);
    area.bottom = std::round(area.bottom - 0.01);

    return transform.inverse().transform(area);
}

void fill(VSTGUI::CDrawContext *context, const VSTGUI::CRect &area, const VSTGUI::CColor &color)
{
    context->setDrawMode(VSTGUI::kAliasing);
    context->setFillColor(color);
    context->drawRect(snap(context, area), VSTGUI::kDrawFilled);
}

// The order of the sides matters, since later ones cover the corners.
void draw_border(VSTGUI::CDrawContext *context, const VSTGUI::CRect &unsnapped_area, const BorderStyle &style, const BorderColors &colors)
{
    auto area = snap(context, unsnapped_area);
    auto line = line_width(context);

    auto &[left, top, right, bottom] = style;
    auto color                       = [&](const BorderLine &side) { return side.is_light ? colors.light : colors.dark; };
    fill(context, {area.left, area.top + left.start * line, area.left + line, area.bottom - left.end * line}, color(left));
    fill(context, {area.left + top.start * line, area.top, area.right - top.end * line, area.top + line}, color(top));
    fill(context, {area.right - line, area.top + right.start * line, area.right, area.bottom - right.end * line}, color(right));
    fill(context, {area.left + bottom.start * line, area.bottom - line, area.right - bottom.end * line, area.bottom}, color(bottom));
}

// The background of a box with a value in it.
void draw_field(VSTGUI::CDrawContext *context, const VSTGUI::CRect &area, const Theme &theme, bool is_enabled)
{
    fill(context, area, is_enabled ? theme.field_background : theme.disabled_field_background);
    draw_border(context, area, INSET, is_enabled ? theme.field_border : theme.border);
}

// The text isn't smoothed, so it has to start on a whole pixel. Half a pixel could be rounded either way.
void draw_symbol(
    VSTGUI::CDrawContext *context,
    VSTGUI::UTF8StringPtr text,
    VSTGUI::CRect         area,
    const VSTGUI::CColor &color,
    VSTGUI::CHoriTxtAlign alignment = VSTGUI::kLeftText
)
{
    if (alignment != VSTGUI::kLeftText)
    {
        auto space  = area.getWidth() - context->getStringWidth(text);
        area.left  += alignment == VSTGUI::kCenterText ? space / 2.0 : space;
    }

    // VSTGUI rounds the position before scaling it. Do the same here, then move it the rest of the way to a whole pixel.
    area.left = std::round(area.left);
    VSTGUI::CPoint start{area.left, area.top};
    auto           transform = context->getCurrentTransform();
    transform.transform(start);
    auto                            offset = (std::round(start.x + 0.01) - start.x) / transform.m11;
    VSTGUI::CDrawContext::Transform moved{*context, VSTGUI::CGraphicsTransform{}.translate(offset, 0.0)};
    context->setFontColor(color);
    context->drawString(text, area, VSTGUI::kLeftText, false);
}

// Tahoma has more space above its letters than below them, so this moves them to the middle.
void draw_text(
    VSTGUI::CDrawContext *context,
    VSTGUI::UTF8StringPtr text,
    VSTGUI::CRect         area,
    const VSTGUI::CColor &color,
    VSTGUI::CHoriTxtAlign alignment = VSTGUI::kLeftText
)
{
    area.offset(0.0, -1.0);
    draw_symbol(context, text, area, color, alignment);
}

// For symbols that look pressed into the window when they're off.
void draw_window_symbol(
    VSTGUI::CDrawContext *context,
    VSTGUI::UTF8StringPtr text,
    const VSTGUI::CRect  &area,
    const Theme          &theme,
    const VSTGUI::CColor &color,
    bool                  is_enabled,
    VSTGUI::CHoriTxtAlign alignment = VSTGUI::kLeftText
)
{
    if (!is_enabled)
    {
        auto shadow = area;
        shadow.offset(1.0, 1.0);
        draw_symbol(context, text, shadow, theme.disabled_shadow, alignment);
    }

    draw_symbol(context, text, area, is_enabled ? color : theme.disabled_text, alignment);
}

// The same for text.
void draw_window_text(
    VSTGUI::CDrawContext *context,
    VSTGUI::UTF8StringPtr text,
    VSTGUI::CRect         area,
    const Theme          &theme,
    const VSTGUI::CColor &color,
    bool                  is_enabled,
    VSTGUI::CHoriTxtAlign alignment = VSTGUI::kLeftText
)
{
    area.offset(0.0, -1.0);
    draw_window_symbol(context, text, area, theme, color, is_enabled, alignment);
}

// Adds the state every control here has to one of VSTGUI's.
template <class Base>
class SteamView : public Base,
                  public SteamControl
{
public:
    template <class... Arguments>
    explicit SteamView(const Theme &theme, Arguments &&...arguments) : Base{std::forward<Arguments>(arguments)...}, m_theme{theme}
    {}

    bool is_enabled() const override { return m_is_enabled; }

    void set_enabled(bool is_enabled) override
    {
        if (m_is_enabled != is_enabled)
        {
            m_is_enabled = is_enabled;
            this->invalid();
        }
    }

    bool wantsFocus() const override { return m_is_enabled && Base::wantsFocus(); }

    void onMouseDownEvent(VSTGUI::MouseDownEvent &event) override
    {
        if (m_is_enabled)
        {
            Base::onMouseDownEvent(event);
        }
    }

    void onMouseWheelEvent(VSTGUI::MouseWheelEvent &event) override
    {
        if (m_is_enabled)
        {
            Base::onMouseWheelEvent(event);
        }
    }

    void onKeyboardEvent(VSTGUI::KeyboardEvent &event) override
    {
        if (m_is_enabled)
        {
            Base::onKeyboardEvent(event);
        }
    }

    VSTGUI::CMouseEventResult onMouseEntered(VSTGUI::CPoint &where, const VSTGUI::CButtonState &buttons) override
    {
        m_is_hovered = true;
        this->invalid();

        return Base::onMouseEntered(where, buttons);
    }

    VSTGUI::CMouseEventResult onMouseExited(VSTGUI::CPoint &where, const VSTGUI::CButtonState &buttons) override
    {
        m_is_hovered = false;
        this->invalid();

        return Base::onMouseExited(where, buttons);
    }

protected:
    bool is_source() const noexcept { return m_theme.id == ThemeId::Source; }

    const Theme                             &m_theme;
    VSTGUI::SharedPointer<VSTGUI::CFontDesc> m_text_font   = create_text_font();
    VSTGUI::SharedPointer<VSTGUI::CFontDesc> m_symbol_font = create_symbol_font();
    bool                                     m_is_enabled  = true;
    bool                                     m_is_hovered{};
};

class SteamLabel final : public SteamView<VSTGUI::CTextLabel>
{
public:
    explicit SteamLabel(const Theme &theme) : SteamView{theme, VSTGUI::CRect{}} { CTextLabel::setMouseEnabled(false); }

    void draw(VSTGUI::CDrawContext *context) override
    {
        context->setFont(getFont());
        draw_window_text(context, getText(), getViewSize(), m_theme, getFontColor(), m_is_enabled, getHoriAlign());
        setDirty(false);
    }
};

// The line between two parts of a window. It's a border with nothing inside.
class SteamDivider final : public VSTGUI::CView
{
public:
    explicit SteamDivider(const Theme &theme) : CView{VSTGUI::CRect{}}, m_border{theme.border} { CView::setMouseEnabled(false); }

    void draw(VSTGUI::CDrawContext *context) override
    {
        auto area     = snap(context, getViewSize());
        auto width    = line_width(context) * 2.0;
        bool is_level = area.getWidth() > area.getHeight();
        if (is_level)
        {
            area.bottom = area.top + width;
        }
        else
        {
            area.right = area.left + width;
        }

        draw_border(context, area, INSET, m_border);
        setDirty(false);
    }

private:
    BorderColors m_border{};
};

// Three lines to grab a row by. The list handles the drag itself.
class SteamDragHandle final : public SteamView<VSTGUI::CView>
{
public:
    explicit SteamDragHandle(const Theme &theme) : SteamView{theme, VSTGUI::CRect{}} {}

    void draw(VSTGUI::CDrawContext *context) override
    {
        constexpr auto WIDTH = 9.0;
        constexpr auto GAP   = 4.0;

        // Round all three lines together. On its own, a line between two pixels could round to nothing.
        auto center = getViewSize().getCenter();
        auto line   = line_width(context);
        auto area   = snap(context, {center.x - WIDTH / 2.0, center.y - GAP, center.x + WIDTH / 2.0, center.y + GAP + line});
        auto color  = !m_is_enabled ? m_theme.disabled_text : m_is_hovered ? m_theme.bright_text : m_theme.dim_text;
        for (std::int32_t i{}; i < 3; ++i)
        {
            auto top = area.top + i * GAP;
            fill(context, {area.left, top, area.right, top + line}, color);
        }

        setDirty(false);
    }

    VSTGUI::CMouseEventResult onMouseEntered(VSTGUI::CPoint &where, const VSTGUI::CButtonState &buttons) override
    {
        if (m_is_enabled)
        {
            getFrame()->setCursor(VSTGUI::kCursorVSize);
        }

        return SteamView::onMouseEntered(where, buttons);
    }

    VSTGUI::CMouseEventResult onMouseExited(VSTGUI::CPoint &where, const VSTGUI::CButtonState &buttons) override
    {
        getFrame()->setCursor(VSTGUI::kCursorDefault);

        return SteamView::onMouseExited(where, buttons);
    }
};

// The background of controls that belong together.
class SteamBox final : public VSTGUI::CView
{
public:
    SteamBox(const VSTGUI::CColor &color, const BorderStyle &style, const BorderColors &border) :
        CView{VSTGUI::CRect{}}, m_color{color}, m_style{style}, m_border{border}
    {
        CView::setMouseEnabled(false);
    }

    void draw(VSTGUI::CDrawContext *context) override
    {
        fill(context, getViewSize(), m_color);
        draw_border(context, getViewSize(), m_style, m_border);
        setDirty(false);
    }

private:
    VSTGUI::CColor m_color{};
    BorderStyle    m_style{};
    BorderColors   m_border{};
};

class SteamButton final : public SteamView<VSTGUI::CTextButton>
{
public:
    // An arrow button has a symbol for its title.
    SteamButton(const Theme &theme, bool is_arrow) : SteamView{theme, VSTGUI::CRect{}}, m_is_arrow{is_arrow} {}

    void draw(VSTGUI::CDrawContext *context) override
    {
        auto area = getViewSize();
        fill(context, area, m_theme.window_background);

        bool is_pressed = getValue() == getMax();
        if (is_pressed || !m_is_focused)
        {
            draw_border(context, area, is_pressed ? INSET : RAISED, m_theme.border);
        }
        else
        {
            // The button that was used last has an outline.
            fill(context, area, m_theme.focus_border);
            auto inside = snap(context, area);
            inside.inset(line_width(context), line_width(context));
            fill(context, inside, m_theme.window_background);
            draw_border(context, inside, RAISED, m_theme.border);
        }

        // The pressed border moves the text.
        if (is_pressed)
        {
            area.offset(is_source() ? 2.0 : 1.0, 1.0);
        }

        context->setFont(m_is_arrow ? m_symbol_font : m_text_font);
        if (m_is_arrow)
        {
            draw_window_symbol(context, getTitle(), area, m_theme, m_theme.button_text, m_is_enabled, VSTGUI::kCenterText);
        }
        else
        {
            area.left += BUTTON_TEXT_INSET;
            draw_window_text(context, getTitle(), area, m_theme, m_theme.button_text, m_is_enabled);
        }

        setDirty(false);
    }

    VSTGUI::CMouseEventResult onMouseMoved(VSTGUI::CPoint &where, const VSTGUI::CButtonState &buttons) override
    {
        // These are small, so moving off of one by a few pixels while it's pressed shouldn't cancel the click.
        constexpr auto TOLERANCE = 10.0;

        auto area      = getViewSize();
        auto tolerated = area;
        tolerated.extend(TOLERANCE, TOLERANCE);
        if (!isEditing() || !tolerated.pointInside(where))
        {
            return SteamView::onMouseMoved(where, buttons);
        }

        VSTGUI::CPoint inside{std::clamp(where.x, area.left, area.right), std::clamp(where.y, area.top, area.bottom)};

        return SteamView::onMouseMoved(inside, buttons);
    }

    void takeFocus() override
    {
        SteamView::takeFocus();
        m_is_focused = true;
        invalid();
    }

    void looseFocus() override
    {
        SteamView::looseFocus();
        m_is_focused = false;
        invalid();
    }

private:
    bool m_is_arrow{};
    bool m_is_focused{};
};

// It's drawn because the one in Tahoma looks lopsided at this size. A heart should be red, so it's the same in every theme.
void draw_heart(VSTGUI::CDrawContext *context, const VSTGUI::CRect &area)
{
    auto path  = VSTGUI::owned(context->createGraphicsPath());
    auto point = [&](double x, double y) { return VSTGUI::CPoint{area.left + x * area.getWidth(), area.top + y * area.getHeight()}; };
    path->beginSubpath(point(0.5, 0.22));
    path->addBezierCurve(point(0.4, -0.08), point(0.0, -0.08), point(0.0, 0.32));
    path->addBezierCurve(point(0.0, 0.6), point(0.3, 0.8), point(0.5, 1.0));
    path->addBezierCurve(point(0.7, 0.8), point(1.0, 0.6), point(1.0, 0.32));
    path->addBezierCurve(point(1.0, -0.08), point(0.6, -0.08), point(0.5, 0.22));
    path->closeSubpath();

    context->setDrawMode(VSTGUI::kAntiAliasing);
    context->setFillColor({255, 60, 60});
    context->drawGraphicsPath(path, VSTGUI::CDrawContext::kPathFilled);
}

// Text that does something when it's clicked. It can have a red heart in front of it.
class SteamLink final : public SteamView<VSTGUI::CTextButton>
{
public:
    SteamLink(const Theme &theme, bool has_heart) : SteamView{theme, VSTGUI::CRect{}}, m_has_heart{has_heart}
    {
        m_text_font->setStyle(VSTGUI::kUnderlineFace);
    }

    void draw(VSTGUI::CDrawContext *context) override
    {
        auto area = getViewSize();
        if (m_has_heart)
        {
            draw_heart(context, {area.left, area.top + 7.0, area.left + 12.0, area.top + 18.0});
            area.left += 17.0;
        }

        context->setFont(m_text_font);
        draw_text(context, getTitle(), area, m_is_hovered ? m_theme.bright_text : m_theme.dim_text);

        // The empty space after the text isn't part of the link.
        auto link  = getViewSize();
        link.right = std::min(link.right, area.left + context->getStringWidth(getTitle()));
        setMouseableArea(link);
        setDirty(false);
    }

private:
    bool m_has_heart{};
};

// The open tab is the disabled one, since clicking it would do nothing. It covers the top edge of the box below it, so they look like one piece.
class SteamTab final : public SteamView<VSTGUI::CTextButton>
{
public:
    explicit SteamTab(const Theme &theme) : SteamView{theme, VSTGUI::CRect{}} {}

    void draw(VSTGUI::CDrawContext *context) override
    {
        auto area = snap(context, getViewSize());
        if (m_is_enabled)
        {
            area.top    += 2.0;
            area.bottom -= 1.0;
        }

        auto  line   = line_width(context);
        auto &border = m_theme.border;
        fill(context, area, m_is_enabled ? m_theme.window_background : m_theme.box_background);
        fill(context, {area.left, area.top, area.left + line, area.bottom}, border.light);
        fill(context, {area.left, area.top, area.right, area.top + line}, border.light);
        fill(context, {area.right - line, area.top + (is_source() ? line : 0.0), area.right, area.bottom}, border.dark);
        if (is_source() && !m_is_enabled)
        {
            // The top edge of the page starts again under the last pixel of the open tab.
            fill(context, {area.right - line, area.bottom - line, area.right, area.bottom}, border.light);
        }

        area.left += BUTTON_TEXT_INSET;
        context->setFont(m_text_font);
        draw_text(context, getTitle(), area, m_is_enabled ? m_theme.tab_text : m_theme.open_tab_text);
        setDirty(false);
    }
};

class SteamCheckBox final : public SteamView<VSTGUI::CCheckBox>
{
public:
    explicit SteamCheckBox(const Theme &theme) : SteamView{theme, VSTGUI::CRect{}} {}

    void draw(VSTGUI::CDrawContext *context) override
    {
        auto area  = getViewSize();
        auto box   = area;
        box.top   += std::floor((area.getHeight() - SYMBOL_SIZE) / 2.0) + SPACE_BELOW;
        box.setWidth(SYMBOL_SIZE);
        box.setHeight(SYMBOL_SIZE);

        context->setFont(m_symbol_font);
        draw_symbol(context, CHECK_BOX_FILL, box, m_is_enabled ? m_theme.field_background : m_theme.disabled_check_background);
        draw_symbol(context, CHECK_BOX_DARK, box, m_theme.border.dark);
        draw_symbol(context, CHECK_BOX_LIGHT, box, m_theme.border.light);

        bool is_checked = getValueNormalized() >= 0.5f;
        if (is_checked)
        {
            auto mark = box;
            mark.offset(0.0, 1.0);
            draw_symbol(context, CHECK_MARK, mark, m_is_enabled ? m_theme.checked_text : m_theme.disabled_mark);
        }

        context->setFont(m_text_font);
        area.left += TEXT_INSET;
        draw_window_text(context, getTitle(), area, m_theme, is_checked ? m_theme.checked_text : m_theme.button_text, m_is_enabled);
        setDirty(false);
    }

    // VSTGUI's own outline follows its own box.
    bool getFocusPath(VSTGUI::CGraphicsPath &) override { return true; }

private:
    static constexpr auto TEXT_INSET = SYMBOL_SIZE + 6.0;

    // The box doesn't fill its symbol.
    static constexpr auto SPACE_BELOW = 2.0;
};

// The Steam theme has a bar made of blocks. They're small, since most of these bars are short. The Source theme has a real slider.
class SteamSlider final : public SteamView<VSTGUI::CSlider>
{
public:
    explicit SteamSlider(const Theme &theme) : SteamView{theme, VSTGUI::CRect{}, nullptr, -1, 0, 0, nullptr, nullptr}
    {
        setSliderMode(VSTGUI::CSliderMode::FreeClick);
    }

    // VSTGUI works out the mouse's range from the handle's size here.
    void setViewSize(const VSTGUI::CRect &size, bool is_invalid) override
    {
        setHandleSizePrivate(is_source() ? KNOB_WIDTH : PADDING * 2.0, size.getHeight());
        CSlider::setViewSize(size, is_invalid);
    }

    // VSTGUI only moves horizontal sliders with a sideways wheel, which goes the other way.
    void onMouseWheelEvent(VSTGUI::MouseWheelEvent &event) override
    {
        if (event.deltaX == 0.0)
        {
            event.deltaX = -event.deltaY;
        }

        SteamView::onMouseWheelEvent(event);
    }

    void draw(VSTGUI::CDrawContext *context) override
    {
        is_source() ? draw_knob(context) : draw_blocks(context);
        setDirty(false);
    }

    // VSTGUI's own outline follows its own box.
    bool getFocusPath(VSTGUI::CGraphicsPath &) override { return true; }

private:
    void draw_blocks(VSTGUI::CDrawContext *context) const
    {
        auto area = getViewSize();
        area.inset(0.0, (area.getHeight() - HEIGHT) / 2.0);
        fill(context, area, m_theme.field_background);
        draw_border(context, area, INSET, m_theme.field_border);

        // Some fill up from the middle, like a pan.
        auto count       = (std::int32_t)((area.getWidth() - PADDING * 2.0 + BLOCK_GAP) / (BLOCK_WIDTH + BLOCK_GAP));
        auto value       = (double)getValueNormalized() * count;
        bool is_centered = (getDrawStyle() & kDrawValueFromCenter) != 0;
        auto start       = is_centered ? count / 2.0 : 0.0;
        auto lit_start   = std::min(start, value);
        auto lit_end     = std::max(start, value);
        auto scale       = context->getCurrentTransform().m11;
        auto block_width = std::round(BLOCK_WIDTH * scale) / scale;
        for (std::int32_t i{}; i < count; ++i)
        {
            auto left   = area.left + PADDING + i * (BLOCK_WIDTH + BLOCK_GAP);
            bool is_lit = std::min(lit_end, i + 1.0) - std::max(lit_start, (double)i) >= 0.5;
            auto color  = !is_lit ? m_theme.window_background : m_is_enabled ? m_theme.value_text : m_theme.disabled_value_text;
            auto block  = snap(context, {left, area.top + PADDING, left + BLOCK_WIDTH, area.bottom - PADDING});
            block.right = block.left + block_width;
            fill(context, block, color);
        }

        if (is_centered)
        {
            auto middle = std::floor((area.left + area.right) / 2.0);
            fill(context, {middle - 1.0, area.bottom + 1.0, middle + 1.0, area.bottom + 3.0}, m_is_enabled ? m_theme.text : m_theme.dim_text);
        }
    }

    // Looks like the sliders in Half-Life 2's menus. The ticks split the track into an even number of parts, so there's always one in the middle.
    void draw_knob(VSTGUI::CDrawContext *context) const
    {
        auto &view = getViewSize();
        auto  top  = view.top + TRACK_TOP;

        VSTGUI::CRect track{view.left, top, view.right, top + TRACK_HEIGHT};
        fill(context, track, m_theme.track);
        draw_border(context, track, INSET, m_theme.track_border);

        auto tick_top  = top + KNOB_WIDTH;
        auto draw_tick = [&](double x, double offset, const VSTGUI::CColor &color)
        {
            auto tick  = snap(context, {x + offset, tick_top + offset, x + offset + 1.0, tick_top + offset + TICK_HEIGHT});
            tick.right = tick.left + line_width(context);
            fill(context, tick, color);
        };

        auto travel = view.getWidth() - KNOB_WIDTH;
        auto count  = view.getWidth() < SHORT_WIDTH ? 4 : 10;
        for (std::int32_t i{}; i <= count; ++i)
        {
            auto x = std::floor(view.left + KNOB_WIDTH / 2.0 + i * travel / count);
            if (!m_is_enabled)
            {
                draw_tick(x, 1.0, m_theme.disabled_shadow);
            }

            draw_tick(x, 0.0, m_is_enabled ? m_theme.tick : m_theme.disabled_text);
        }

        auto          left   = std::floor(view.left + travel * (double)getValueNormalized());
        auto          center = top + TRACK_HEIGHT / 2.0;
        VSTGUI::CRect knob{left, center - KNOB_HEIGHT / 2.0, left + KNOB_WIDTH, center + KNOB_HEIGHT / 2.0};
        fill(context, knob, m_theme.knob);
        draw_border(context, knob, RAISED, m_theme.knob_border);
    }

    static constexpr auto HEIGHT      = 16.0;
    static constexpr auto PADDING     = 3.0;
    static constexpr auto BLOCK_WIDTH = 4.0;
    static constexpr auto BLOCK_GAP   = 2.0;

    static constexpr auto TRACK_TOP    = 8.0;
    static constexpr auto TRACK_HEIGHT = 4.0;
    static constexpr auto KNOB_WIDTH   = 8.0;
    static constexpr auto KNOB_HEIGHT  = 16.0;
    static constexpr auto TICK_HEIGHT  = 5.0;

    // Ten parts would put the ticks too close together below this.
    static constexpr auto SHORT_WIDTH = 100.0;
};

// Shows a value, which can be typed in too.
class SteamTextBox final : public SteamView<VSTGUI::CTextEdit>
{
public:
    explicit SteamTextBox(const Theme &theme) : SteamView{theme, VSTGUI::CRect{}, nullptr, -1}
    {
        // The box that Windows shows while typing uses these.
        CTextEdit::setFont(m_text_font);
        CTextEdit::setFontColor(m_theme.value_text);
        CTextEdit::setBackColor(m_theme.field_background);
        CTextEdit::setHoriAlign(VSTGUI::kLeftText);
        CTextEdit::setTextInset({TEXT_INSET, 0.0});
    }

    void draw(VSTGUI::CDrawContext *context) override
    {
        auto area = getViewSize();
        draw_field(context, area, m_theme, m_is_enabled);

        area.left += TEXT_INSET;
        context->setFont(m_text_font);
        draw_text(context, getText(), area, m_is_enabled ? m_theme.value_text : m_theme.disabled_value_text);
        setDirty(false);
    }

private:
    static constexpr auto TEXT_INSET = 4.0;
};

class SteamDropDown final : public SteamView<VSTGUI::COptionMenu>
{
public:
    explicit SteamDropDown(const Theme &theme) : SteamView{theme, VSTGUI::CRect{}, nullptr, -1} {}

    void draw(VSTGUI::CDrawContext *context) override
    {
        auto area = getViewSize();
        draw_field(context, area, m_theme, m_is_enabled);

        VSTGUI::CRect arrow{area.right - SYMBOL_SIZE - 3.0, area.top, area.right - 3.0, area.bottom};
        context->setFont(m_symbol_font);
        draw_window_symbol(
            context, ARROW_DOWN, arrow, m_theme, m_is_hovered ? m_theme.bright_text : m_theme.dim_text, m_is_enabled, VSTGUI::kCenterText
        );

        area.left  += TEXT_INSET;
        area.right  = arrow.left;
        context->setFont(m_text_font);

        // The notes are actions, so none of them is ever the selected one.
        auto                 *item    = getCurrent();
        bool                  is_note = item == nullptr || dynamic_cast<VSTGUI::CCommandMenuItem *>(item) != nullptr;
        std::array<char, 256> text{};
        std::uint32_t         size{};
        bool                  has_text = getAttribute(DROP_DOWN_TEXT_ATTRIBUTE, text.size() - 1, text.data(), size);
        auto                 *title    = has_text ? text.data() : is_note ? "Pick a note" : item->getTitle().data();
        draw_text(context, title, area, m_is_enabled ? m_theme.value_text : m_theme.disabled_value_text);
        setDirty(false);
    }

private:
    static constexpr auto TEXT_INSET = 4.0;
};

// How long an arrow has to be held before it repeats, and how often it does then.
constexpr std::uint32_t REPEAT_DELAY_MILLISECONDS = 400;
constexpr std::uint32_t REPEAT_MILLISECONDS       = 50;

constexpr auto ARROW_STEP = 28.0;

} // namespace

void place_view(VSTGUI::CView *view, const VSTGUI::CRect &size)
{
    view->setViewSize(size);
    view->setMouseableArea(size);
}

VSTGUI::SharedPointer<VSTGUI::CVSTGUITimer> run_later(std::uint32_t milliseconds, std::function<void()> action)
{
    return VSTGUI::makeOwned<VSTGUI::CVSTGUITimer>(
        [action = std::move(action)](VSTGUI::CVSTGUITimer *timer)
        {
            timer->stop();
            action();
        },
        milliseconds
    );
}

VSTGUI::SharedPointer<VSTGUI::CFontDesc> create_text_font()
{
    // With its line spacing, Tahoma is 16 pixels tall at this size.
    return VSTGUI::makeOwned<VSTGUI::CFontDesc>("Tahoma", 13.0);
}

void set_enabled(VSTGUI::CView *view, bool is_enabled)
{
    auto *control = dynamic_cast<SteamControl *>(view);
    if (control != nullptr)
    {
        control->set_enabled(is_enabled);
    }

    auto *container = view->asViewContainer();
    if (container != nullptr)
    {
        container->forEachChild([&](VSTGUI::CView *child) { set_enabled(child, is_enabled); });
    }
}

VSTGUI::CView *create_steam_control(std::string_view name, const Theme &theme)
{
    // The Source theme only has raised boxes.
    auto &page_border = theme.id == ThemeId::Source ? RAISED : INSET;

    return name == "SteamLabel"      ? (VSTGUI::CView *)new SteamLabel{theme}
         : name == "SteamDivider"    ? (VSTGUI::CView *)new SteamDivider{theme}
         : name == "SteamDragHandle" ? (VSTGUI::CView *)new SteamDragHandle{theme}
         : name == "SteamLightBox"   ? (VSTGUI::CView *)new SteamBox{theme.box_background, RAISED, theme.border}
         : name == "SteamDarkBox"    ? (VSTGUI::CView *)new SteamBox{theme.dark_box_background, page_border, theme.border}
         : name == "SteamTabPage"    ? (VSTGUI::CView *)new SteamBox{theme.box_background, page_border, theme.border}
         : name == "SteamDisplayBox" ? (VSTGUI::CView *)new SteamBox{theme.box_background, INSET, theme.border}
         : name == "SteamButton"     ? (VSTGUI::CView *)new SteamButton{theme, false}
         : name == "SteamArrow"      ? (VSTGUI::CView *)new SteamButton{theme, true}
         : name == "SteamLink"       ? (VSTGUI::CView *)new SteamLink{theme, false}
         : name == "SteamHeartLink"  ? (VSTGUI::CView *)new SteamLink{theme, true}
         : name == "SteamTab"        ? (VSTGUI::CView *)new SteamTab{theme}
         : name == "SteamCheckBox"   ? (VSTGUI::CView *)new SteamCheckBox{theme}
         : name == "SteamSlider"     ? (VSTGUI::CView *)new SteamSlider{theme}
         : name == "SteamTextBox"    ? (VSTGUI::CView *)new SteamTextBox{theme}
         : name == "SteamDropDown"   ? (VSTGUI::CView *)new SteamDropDown{theme}
                                     : nullptr;
}

VSTGUI::CTextLabel *
add_steam_label(VSTGUI::CViewContainer &container, const Theme &theme, std::string_view text, const VSTGUI::CRect &size, const VSTGUI::CColor &color)
{
    auto *label = add_steam_control<VSTGUI::CTextLabel>(container, theme, "SteamLabel", size);
    label->setFont(create_text_font());
    label->setFontColor(color);
    label->setHoriAlign(VSTGUI::kLeftText);
    label->setText(std::string{text}.c_str());

    return label;
}

SteamScrollBar::SteamScrollBar(const Theme &theme, const VSTGUI::CRect &size, std::function<void(double)> on_scroll) :
    CView{size}, m_theme{theme}, m_on_scroll{std::move(on_scroll)}, m_symbol_font{create_symbol_font()},
    m_timer{VSTGUI::makeOwned<VSTGUI::CVSTGUITimer>(
        [this](VSTGUI::CVSTGUITimer *timer)
        {
            timer->setFireTime(REPEAT_MILLISECONDS);
            scroll_by(m_pressed == Part::Up ? -ARROW_STEP : ARROW_STEP);
        },
        REPEAT_DELAY_MILLISECONDS,
        false
    )}
{}

void SteamScrollBar::set_position(double position, double furthest)
{
    m_position = position;
    m_furthest = furthest;
    invalid();
}

VSTGUI::CRect SteamScrollBar::up_button() const
{
    auto area = getViewSize();

    return {area.left, area.top, area.right - 1.0, area.top + WIDTH};
}

VSTGUI::CRect SteamScrollBar::down_button() const
{
    auto area = getViewSize();

    return {area.left, area.bottom - WIDTH, area.right - 1.0, area.bottom};
}

VSTGUI::CRect SteamScrollBar::track() const
{
    auto area = getViewSize();

    return {area.left, area.top + WIDTH, area.right - 1.0, area.bottom - WIDTH};
}

VSTGUI::CRect SteamScrollBar::handle() const
{
    auto area   = track();
    auto height = std::round(area.getHeight() * getHeight() / (getHeight() + m_furthest));
    auto top    = area.top + (m_furthest > 0.0 ? std::round((area.getHeight() - height) * m_position / m_furthest) : 0.0);

    return {area.left, top, area.right, top + height};
}

void SteamScrollBar::draw(VSTGUI::CDrawContext *context)
{
    // The buttons and the track are a pixel narrower than the whole bar.
    fill(context, getViewSize(), m_theme.box_background);
    fill(context, track(), m_theme.scroll_background);

    auto draw_button = [&](const VSTGUI::CRect &area, VSTGUI::UTF8StringPtr arrow, Part part, double offset)
    {
        fill(context, area, m_theme.window_background);
        draw_border(context, area, m_pressed == part ? INSET : SCROLL_BUTTON, m_theme.border);
        auto symbol = area;
        symbol.offset(0.0, offset);
        context->setFont(m_symbol_font);
        draw_symbol(context, arrow, symbol, m_theme.scroll_arrow, VSTGUI::kCenterText);
    };

    draw_button(up_button(), ARROW_UP, Part::Up, 1.0);
    draw_button(down_button(), ARROW_DOWN, Part::Down, -1.0);

    auto area = handle();
    fill(context, area, m_theme.scroll_handle);
    draw_border(context, area, RAISED, m_theme.scroll_border);
    setDirty(false);
}

void SteamScrollBar::scroll_by(double distance)
{
    m_on_scroll(std::clamp(m_position + distance, 0.0, m_furthest));
}

VSTGUI::CMouseEventResult SteamScrollBar::onMouseDown(VSTGUI::CPoint &where, const VSTGUI::CButtonState &buttons)
{
    if (!buttons.isLeftButton())
    {
        return VSTGUI::kMouseEventNotHandled;
    }

    auto area = handle();
    if (up_button().pointInside(where) || down_button().pointInside(where))
    {
        m_pressed = up_button().pointInside(where) ? Part::Up : Part::Down;
        m_timer->setFireTime(REPEAT_DELAY_MILLISECONDS);
        m_timer->start();
        scroll_by(m_pressed == Part::Up ? -ARROW_STEP : ARROW_STEP);
        invalid();
    }
    else if (area.pointInside(where))
    {
        m_pressed     = Part::Handle;
        m_grab_offset = where.y - area.top;
    }
    else
    {
        scroll_by(where.y < area.top ? -getHeight() : getHeight());
    }

    return VSTGUI::kMouseEventHandled;
}

VSTGUI::CMouseEventResult SteamScrollBar::onMouseMoved(VSTGUI::CPoint &where, const VSTGUI::CButtonState &)
{
    if (m_pressed != Part::Handle)
    {
        return VSTGUI::kMouseEventNotHandled;
    }

    auto travel = track().getHeight() - handle().getHeight();
    if (travel > 0.0)
    {
        m_on_scroll(std::clamp((where.y - m_grab_offset - track().top) / travel, 0.0, 1.0) * m_furthest);
    }

    return VSTGUI::kMouseEventHandled;
}

void SteamScrollBar::release()
{
    m_timer->stop();
    m_pressed = Part::None;
    invalid();
}

VSTGUI::CMouseEventResult SteamScrollBar::onMouseUp(VSTGUI::CPoint &, const VSTGUI::CButtonState &)
{
    release();

    return VSTGUI::kMouseEventHandled;
}

VSTGUI::CMouseEventResult SteamScrollBar::onMouseCancel()
{
    release();

    return VSTGUI::kMouseEventHandled;
}

bool SteamScrollBar::removed(VSTGUI::CView *parent)
{
    m_timer->stop();

    return CView::removed(parent);
}

} // namespace source_dsp
