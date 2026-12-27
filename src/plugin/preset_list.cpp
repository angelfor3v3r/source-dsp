#include "preset_list.hpp"

#include "effect/catalog.hpp"
#include "effect/preset_values.hpp"
#include "engine/engine.hpp"
#include "parameters.hpp"
#include "smooth_scroll_view.hpp"
#include "steam_controls.hpp"
#include "theme.hpp"

#include <vstgui/lib/cframe.h>
#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/controls/coptionmenu.h>
#include <vstgui/lib/controls/cparamdisplay.h>
#include <vstgui/lib/controls/cslider.h>
#include <vstgui/lib/controls/ctextedit.h>
#include <vstgui/lib/crect.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/cviewcontainer.h>
#include <vstgui/lib/vstguibase.h>
#include <vstgui/lib/vstguifwd.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

namespace source_dsp
{

namespace
{

constexpr auto WIDTH = 315.0;

// These match the rows in the list of effects.
constexpr auto ROW_HEIGHT     = 24.0;
constexpr auto ROW_STEP       = 30.0;
constexpr auto SECTION_TOP    = 12.0;
constexpr auto SECTION_BOTTOM = 4.0;

// Every effect starts with a divider, and this hides the first one.
constexpr auto FIRST_TOP = -4.0;

constexpr auto WHEEL_STEP = 0.01f;

auto row_size(double left, double top, double width)
{
    return VSTGUI::CRect{left, top, left + width, top + ROW_HEIGHT};
}

// From 0 to 1.
auto to_slider(const PresetKnob &knob, float value)
{
    auto clamped = std::clamp(value, knob.minimum, knob.maximum);

    return knob.is_logarithmic ? std::log(clamped / knob.minimum) / std::log(knob.maximum / knob.minimum)
                               : (clamped - knob.minimum) / (knob.maximum - knob.minimum);
}

auto from_slider(const PresetKnob &knob, float position) noexcept
{
    return knob.is_logarithmic ? knob.minimum * std::pow(knob.maximum / knob.minimum, position) : std::lerp(knob.minimum, knob.maximum, position);
}

// Rounds to what the text box shows.
auto round_value(const PresetKnob &knob, float value) noexcept
{
    auto scale = std::pow(10.0f, (float)knob.decimals);

    return std::round(value * scale) / scale;
}

// Moves far enough to change a knob that only has a few values.
auto wheel_step(const PresetKnob &knob) noexcept
{
    return knob.is_logarithmic ? WHEEL_STEP : std::max(WHEEL_STEP, std::pow(10.0f, (float)-knob.decimals) / (knob.maximum - knob.minimum));
}

auto shown_value(const PresetKnob &knob, float value) noexcept
{
    return knob.is_zero_one && value == 0.0f ? 1.0f : value;
}

// Changed presets have the same mark in the menu.
auto mark_name(std::string_view name, bool is_changed) noexcept
{
    return std::format("{}{}", name, is_changed ? " *" : "");
}

} // namespace

PresetList::PresetList(const Theme &theme, std::function<void(const PresetChange &)> on_change, std::function<void(bool)> on_edit) :
    CViewContainer{{}}, m_theme{theme}, m_on_change{std::move(on_change)}, m_on_edit{std::move(on_edit)}
{
    add_rows();
}

void PresetList::show(std::size_t slot, const CatalogPreset &preset, PresetValues values, bool is_locked)
{
    if (slot != m_slot)
    {
        // An open text box still belongs to the old preset.
        auto *frame = getFrame();
        if (frame != nullptr && frame->getFocusView() != nullptr && isChild(frame->getFocusView(), true))
        {
            frame->setFocusView(nullptr);
        }

        // The mouse wheel ends its edit a moment later, and by then its slider is gone.
        finish_edit();
        m_slot   = slot;
        m_preset = preset.is_available ? preset.effects : EnginePreset{};
        add_rows();
    }
    else if (values == m_values && is_locked == m_is_locked)
    {
        return;
    }

    m_values    = values;
    m_is_locked = is_locked;
    show_values();
}

bool PresetList::attached(VSTGUI::CView *parent)
{
    bool is_attached = CViewContainer::attached(parent);
    fit_scroll_view();

    return is_attached;
}

void PresetList::controlBeginEdit(VSTGUI::CControl *)
{
    if (!m_is_editing)
    {
        m_is_editing = true;
        m_on_edit(true);
    }
}

void PresetList::controlEndEdit(VSTGUI::CControl *)
{
    finish_edit();
}

void PresetList::finish_edit()
{
    if (m_is_editing)
    {
        m_is_editing = false;
        m_on_edit(false);
    }
}

void PresetList::valueChanged(VSTGUI::CControl *control)
{
    PresetChange change{.slot = m_slot, .values = m_values};
    auto         found_switch = std::ranges::find(m_switches, control, &EffectSwitch::check_box);
    auto         row          = std::ranges::find_if(
        m_rows, [&](const Row &candidate) { return control == candidate.slider || control == candidate.text_box || control == candidate.menu; }
    );
    if (found_switch != m_switches.end())
    {
        change.values.is_off[found_switch->effect] = control->getValue() < 0.5f;
    }
    else if (row != m_rows.end())
    {
        auto &knob  = row->knob;
        auto  own   = m_preset.values.processors[row->effect][knob.value];
        auto  shown = shown_value(knob, own);
        auto  value = control->getValue();
        if (control == row->slider)
        {
            value = round_value(knob, from_slider(knob, control->getValueNormalized()));
            shown = from_slider(knob, to_slider(knob, shown));
        }

        // Presets can have more decimals than we show. If it looks like the preset's own value again, it has to be exactly that one, or it would
        // still count as changed.
        bool is_own                                       = round_value(knob, value) == round_value(knob, shown);
        change.values.processors[row->effect][knob.value] = is_own ? own : value;
    }

    change.values = clean_values(m_preset, change.values);
    if (change.values != m_values)
    {
        m_values = change.values;
        m_on_change(change);
    }

    // This also fixes the text after typing something that's out of range.
    show_values();
}

void PresetList::add_rows()
{
    m_rows.clear();
    m_switches.clear();
    removeAll();

    auto top = FIRST_TOP;
    for (std::size_t i{}; i < m_preset.types.size(); ++i)
    {
        if (m_preset.types[i] == ProcessorType::None)
        {
            continue;
        }

        add_steam_control<VSTGUI::CView>(*this, m_theme, "SteamDivider", {8.0, top, 307.0, top + 3.0});
        top += SECTION_TOP;
        add_switch(i, top);
        top += ROW_STEP;
        for (auto &&knob : find_knobs(m_preset.types[i], m_preset.values.processors[i]))
        {
            add_knob(i, knob, top);
            top += ROW_STEP;
        }

        top += SECTION_BOTTOM;
    }

    if (m_switches.empty())
    {
        add_steam_label(
            *this,
            m_theme,
            m_slot == 0 ? "Pick a preset to change its values." : "This preset has no values to change.",
            row_size(8.0, 8.0, 290.0),
            m_theme.dim_text
        );
        top = ROW_STEP + SECTION_TOP;
    }

    VSTGUI::CRect size{0.0, 0.0, WIDTH, top};
    setViewSize(size);
    setMouseableArea(size);
    fit_scroll_view();
    invalid();
}

void PresetList::add_switch(std::size_t effect, double top)
{
    auto *check_box = add_steam_control<VSTGUI::CCheckBox>(*this, m_theme, "SteamCheckBox", row_size(8.0, top, 160.0));
    check_box->setDefaultValue(1.0f);
    check_box->setAttribute(RESET_ATTRIBUTE, true);
    check_box->registerControlListener(this);
    m_switches.emplace_back(effect, check_box);
}

void PresetList::add_knob(std::size_t effect, const PresetKnob &knob, double top)
{
    Row  row{.effect = effect, .knob = knob, .name = add_steam_label(*this, m_theme, knob.name, row_size(20.0, top, 98.0), m_theme.text)};
    auto own_value = shown_value(knob, m_preset.values.processors[effect][knob.value]);
    if (!knob.choices.empty())
    {
        row.menu = add_steam_control<VSTGUI::COptionMenu>(*this, m_theme, "SteamDropDown", row_size(118.0, top, 168.0));
        for (auto &&choice : knob.choices)
        {
            row.menu->addEntry(std::string{choice}.c_str());
        }

        row.menu->setStyle(row.menu->getStyle() | VSTGUI::COptionMenu::kCheckStyle);
        row.menu->setDefaultValue(own_value);
        row.menu->setAttribute(RESET_ATTRIBUTE, true);
        row.menu->registerControlListener(this);
        m_rows.emplace_back(row);

        return;
    }

    row.slider = add_steam_control<VSTGUI::CSlider>(*this, m_theme, "SteamSlider", row_size(118.0, top, 108.0));
    row.slider->setWheelInc(wheel_step(knob));
    row.slider->setDefaultValue(to_slider(knob, own_value));
    row.slider->setAttribute(RESET_ATTRIBUTE, true);
    row.slider->registerControlListener(this);

    row.text_box = add_steam_control<VSTGUI::CTextEdit>(*this, m_theme, "SteamTextBox", row_size(232.0, top, 54.0));
    row.text_box->setValueToStringFunction2(
        [decimals = knob.decimals](float value, std::string &text, VSTGUI::CParamDisplay *)
        {
            text = std::format("{:.{}f}", value, decimals);

            return true;
        }
    );

    // Some presets go past the knob's range themselves.
    row.text_box->setMin(std::min(knob.minimum, own_value));
    row.text_box->setMax(std::max(knob.maximum, own_value));

    // The text stays as it was if it doesn't start with a number.
    row.text_box->setStringToValueFunction(
        [](VSTGUI::UTF8StringPtr text, float &value, VSTGUI::CTextEdit *)
        {
            char *end{};
            auto  typed = std::strtof(text, &end);
            if (end != text && std::isfinite(typed))
            {
                value = typed;
            }

            return true;
        }
    );
    row.text_box->setDefaultValue(own_value);
    row.text_box->setAttribute(RESET_ATTRIBUTE, true);
    row.text_box->registerControlListener(this);
    row.unit = add_steam_label(*this, m_theme, knob.unit, row_size(291.0, top, 22.0), m_theme.text);
    m_rows.emplace_back(row);
}

void PresetList::show_values()
{
    for (auto &&[effect, check_box] : m_switches)
    {
        bool is_off = m_values.is_off[effect];
        check_box->setTitle(mark_name(effect_name(m_preset.types[effect]), is_off).c_str());
        check_box->setValue(is_off ? 0.0f : 1.0f);
        check_box->invalid();
        set_enabled(check_box, !m_is_locked);
    }

    for (auto &&row : m_rows)
    {
        for (auto &&view : std::initializer_list<VSTGUI::CView *>{row.slider, row.text_box, row.menu, row.name, row.unit})
        {
            if (view != nullptr)
            {
                set_enabled(view, !m_is_locked && !m_values.is_off[row.effect]);
            }
        }

        auto stored = m_values.processors[row.effect][row.knob.value];
        auto own    = m_preset.values.processors[row.effect][row.knob.value];
        row.name->setText(mark_name(row.knob.name, stored != own).c_str());

        auto value = shown_value(row.knob, stored);
        if (row.menu != nullptr)
        {
            row.menu->setValue(value);
            row.menu->invalid();

            continue;
        }

        // The slider can be between two values. Moving it back to the closest one would undo small steps of the mouse wheel.
        if (round_value(row.knob, from_slider(row.knob, row.slider->getValueNormalized())) != round_value(row.knob, value))
        {
            row.slider->setValueNormalized(to_slider(row.knob, value));
            row.slider->invalid();
        }

        row.text_box->setValue(value);
        row.text_box->invalid();
    }
}

void PresetList::fit_scroll_view()
{
    if (auto *view = find_scroll_view(*this))
    {
        view->set_content_height(getHeight());
    }
}

} // namespace source_dsp
