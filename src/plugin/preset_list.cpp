#include "preset_list.hpp"

#include "drag_list.hpp"
#include "effect/catalog.hpp"
#include "effect/preset_values.hpp"
#include "engine/engine.hpp"
#include "parameters.hpp"
#include "smooth_scroll_view.hpp"
#include "steam_controls.hpp"
#include "theme.hpp"
#include "utility.hpp"

#include <vstgui/lib/cframe.h>
#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/controls/coptionmenu.h>
#include <vstgui/lib/controls/cparamdisplay.h>
#include <vstgui/lib/controls/cslider.h>
#include <vstgui/lib/controls/ctextedit.h>
#include <vstgui/lib/cpoint.h>
#include <vstgui/lib/crect.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/cviewcontainer.h>
#include <vstgui/lib/vstguibase.h>
#include <vstgui/lib/vstguifwd.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <functional>
#include <initializer_list>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
constexpr auto HANDLE_LEFT    = 4.0;
constexpr auto HANDLE_WIDTH   = 18.0;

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
        close_text_box();

        // The mouse wheel ends its edit a moment later, and by then its slider is gone.
        finish_edit();
        m_rows_timer = nullptr;
        m_slot       = slot;
        m_preset     = preset.is_available ? preset.effects : EnginePreset{};
        m_values     = values;
        add_rows();
        fit_scroll_view();
    }
    else if (values == m_values && is_locked == m_is_locked)
    {
        return;
    }

    m_is_locked = is_locked;
    set_values(values);
    show_values();
}

void PresetList::set_values(const PresetValues &values)
{
    bool has_new_effects = values.added != m_values.added;
    m_values             = values;
    if (!has_new_effects)
    {
        return;
    }

    m_rows_timer = run_later(
        1,
        [this]
        {
            close_text_box();
            finish_edit();

            auto *view      = find_scroll_view(*this);
            auto  position  = view != nullptr ? view->position() : 0.0;
            auto  old_types = m_original.types;
            add_rows();

            // New effects go at the end, so show that. Undoing a removal can bring one back anywhere else.
            auto places    = m_values.order | std::views::reverse;
            auto last      = std::ranges::find_if(places, [&](auto &&place) { return m_original.types[place] != ProcessorType::None; });
            bool is_at_end = last != places.end() && old_types[*last] == ProcessorType::None;
            fit_scroll_view(is_at_end ? getHeight() : position);
            show_values();
        }
    );
}

void PresetList::close_text_box()
{
    auto *frame = getFrame();
    if (frame != nullptr && frame->getFocusView() != nullptr && isChild(frame->getFocusView(), true))
    {
        frame->setFocusView(nullptr);
    }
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
    auto found_button = std::ranges::find(m_remove_buttons, control, &RemoveButton::button);
    if (control == m_add_button || found_button != m_remove_buttons.end())
    {
        // A button also reports when it goes back up.
        if (control->getValue() != control->getMax())
        {
            return;
        }

        if (control == m_add_button)
        {
            open_add_menu();
        }
        else
        {
            auto values                        = m_values;
            values.added[found_button->effect] = ProcessorType::None;
            change_values(values);
        }

        return;
    }

    auto values       = m_values;
    auto found_switch = std::ranges::find(m_switches, control, &EffectSwitch::check_box);
    auto row          = std::ranges::find_if(
        m_rows, [&](const Row &candidate) { return control == candidate.slider || control == candidate.text_box || control == candidate.menu; }
    );
    if (found_switch != m_switches.end())
    {
        values.is_off[found_switch->effect] = control->getValue() < 0.5f;
    }
    else if (row != m_rows.end())
    {
        auto &knob  = row->knob;
        auto  own   = m_original.values.processors[row->effect][knob.value];
        auto  shown = shown_value(knob, own);
        auto  value = control->getValue();
        if (control == row->slider)
        {
            value = round_value(knob, from_slider(knob, control->getValueNormalized()));
            shown = from_slider(knob, to_slider(knob, shown));
        }

        // Presets can have more decimals than we show. If it looks like the preset's own value again, it has to be exactly that one, or it would
        // still count as changed.
        bool is_own                                = round_value(knob, value) == round_value(knob, shown);
        values.processors[row->effect][knob.value] = is_own ? own : value;
    }

    change_values(values);
}

void PresetList::change_values(const PresetValues &values)
{
    PresetChange change{.slot = m_slot, .values = clean_values(m_preset, values)};
    if (change.values != m_values)
    {
        set_values(change.values);
        m_on_change(change);
    }

    // This also fixes the text after typing something that's out of range.
    show_values();
}

void PresetList::change_order(const DragList::Order &rows)
{
    // Whatever is left after these is in there twice or has no effect, and cleaning puts those back.
    auto values = m_values;
    for (std::size_t i{}; i < rows.size(); ++i)
    {
        values.order[i] = (std::uint8_t)m_switches[rows[i]].effect;
    }

    change_values(values);
}

void PresetList::open_add_menu()
{
    std::vector<ProcessorType> types{};
    auto                       menu = VSTGUI::makeOwned<VSTGUI::COptionMenu>();
    for (auto &&addition : *m_preset.additions)
    {
        if (m_original.can_add(addition.type))
        {
            types.emplace_back(addition.type);
            menu->addEntry(std::string{effect_name(addition.type)}.c_str());
        }
    }

    VSTGUI::CPoint position{m_add_button->getViewSize().getBottomLeft()};
    localToFrame(position);
    menu->popup(
        getFrame(),
        position,
        [this, slot = m_slot, types](VSTGUI::COptionMenu *closed)
        {
            // Automation can pick another preset while the menu is open.
            auto index = closed->getLastResult();
            if (index < 0 || m_slot != slot)
            {
                return;
            }

            auto effects = m_original;
            auto place   = effects.add(types[(std::size_t)index]);
            if (!place)
            {
                return;
            }

            auto values                      = m_values;
            values.added[place.value()]      = effects.types[place.value()];
            values.processors[place.value()] = effects.values.processors[place.value()];
            values.is_off[place.value()]     = false;

            // Its place could be between two others, but new effects always run last.
            auto position = std::ranges::find(values.order, place.value());
            std::rotate(position, position + 1, values.order.end());
            change_values(values);
        }
    );
}

void PresetList::add_rows()
{
    // Setting the new size puts this back at the top. If it's still scrolled down then, every row ends up too low.
    fit_scroll_view();

    m_rows.clear();
    m_switches.clear();
    m_remove_buttons.clear();
    m_add_button = nullptr;
    removeAll();

    m_original = m_preset;
    for (std::size_t i{}; i < m_values.added.size(); ++i)
    {
        m_original.add(m_values.added[i], i);
    }

    m_list = new DragList{m_theme, [this](const DragList::Order &rows) { change_order(rows); }};
    m_list->setTransparency(true);
    addView(m_list);

    auto effect_count = m_original.types.size() - (std::size_t)std::ranges::count(m_original.types, ProcessorType::None);
    bool has_handles  = m_original.can_reorder && effect_count > 1;
    auto top          = DragList::FIRST_TOP;
    for (std::size_t i{}; i < m_original.types.size(); ++i)
    {
        if (m_original.types[i] == ProcessorType::None)
        {
            continue;
        }

        top += add_section(i, has_handles);
    }

    place_view(m_list, {0.0, 0.0, WIDTH, top});
    m_list->find_rows();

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
    else
    {
        add_steam_control<VSTGUI::CView>(*this, m_theme, "SteamDivider", {8.0, top, 307.0, top + 3.0});
        top          += SECTION_TOP;
        m_add_button  = add_steam_control<VSTGUI::CTextButton>(*this, m_theme, "SteamButton", row_size(8.0, top, 72.0));
        m_add_button->setTitle("Add effect");
        m_add_button->registerControlListener(this);
        add_steam_label(
            *this, m_theme, std::format("{} of {} effects", m_switches.size(), m_preset.limit), row_size(90.0, top, 196.0), m_theme.dim_text
        );
        top += ROW_STEP + SECTION_BOTTOM;
    }

    place_view(this, {0.0, 0.0, WIDTH, top});
    invalid();
}

double PresetList::add_section(std::size_t effect, bool has_handle)
{
    auto *section = new VSTGUI::CViewContainer{{}};
    section->setTransparency(true);
    m_list->addView(section);

    add_steam_control<VSTGUI::CView>(*section, m_theme, "SteamDivider", {8.0, 0.0, 307.0, 3.0});
    add_switch(*section, effect, has_handle);

    auto top = SECTION_TOP + ROW_STEP;
    for (auto &&knob : find_knobs(m_original.types[effect], m_original.values.processors[effect]))
    {
        add_knob(*section, effect, knob, top);
        top += ROW_STEP;
    }

    // The list moves it to its place.
    VSTGUI::CRect size{0.0, 0.0, WIDTH, top + SECTION_BOTTOM};
    place_view(section, size);

    return size.getHeight();
}

void PresetList::add_switch(VSTGUI::CViewContainer &section, std::size_t effect, bool has_handle)
{
    VSTGUI::CView *handle{};
    if (has_handle)
    {
        handle = add_steam_control<VSTGUI::CView>(section, m_theme, "SteamDragHandle", row_size(HANDLE_LEFT, SECTION_TOP, HANDLE_WIDTH));
    }

    auto  left      = has_handle ? HANDLE_LEFT + HANDLE_WIDTH : 8.0;
    auto *check_box = add_steam_control<VSTGUI::CCheckBox>(section, m_theme, "SteamCheckBox", row_size(left, SECTION_TOP, 160.0));
    check_box->setDefaultValue(1.0f);
    check_box->setAttribute(RESET_ATTRIBUTE, true);
    check_box->registerControlListener(this);
    m_switches.emplace_back(effect, check_box, handle);

    if (m_original.values.added[effect] != ProcessorType::None)
    {
        auto *button = add_steam_control<VSTGUI::CTextButton>(section, m_theme, "SteamButton", row_size(232.0, SECTION_TOP, 54.0));
        button->setTitle("Remove");
        button->registerControlListener(this);
        m_remove_buttons.emplace_back(effect, button);
    }
}

void PresetList::add_knob(VSTGUI::CViewContainer &section, std::size_t effect, const PresetKnob &knob, double top)
{
    Row  row{.effect = effect, .knob = knob, .name = add_steam_label(section, m_theme, knob.name, row_size(20.0, top, 98.0), m_theme.text)};
    auto own_value = shown_value(knob, m_original.values.processors[effect][knob.value]);
    if (!knob.choices.empty())
    {
        row.menu = add_steam_control<VSTGUI::COptionMenu>(section, m_theme, "SteamDropDown", row_size(118.0, top, 168.0));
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

    row.slider = add_steam_control<VSTGUI::CSlider>(section, m_theme, "SteamSlider", row_size(118.0, top, 108.0));
    row.slider->setWheelInc(wheel_step(knob));
    row.slider->setDefaultValue(to_slider(knob, own_value));
    row.slider->setAttribute(RESET_ATTRIBUTE, true);
    row.slider->registerControlListener(this);

    row.text_box = add_steam_control<VSTGUI::CTextEdit>(section, m_theme, "SteamTextBox", row_size(232.0, top, 54.0));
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
            auto typed = parse_number(text);
            if (typed && std::isfinite((float)typed.value()))
            {
                value = (float)typed.value();
            }

            return true;
        }
    );
    row.text_box->setDefaultValue(own_value);
    row.text_box->setAttribute(RESET_ATTRIBUTE, true);
    row.text_box->registerControlListener(this);
    row.unit = add_steam_label(section, m_theme, knob.unit, row_size(291.0, top, 22.0), m_theme.text);
    m_rows.emplace_back(row);
}

void PresetList::show_values()
{
    // The list's rows are in the same order as the switches.
    DragList::Order order{};
    for (auto &&place : m_values.order)
    {
        auto found = std::ranges::find(m_switches, place, &EffectSwitch::effect);
        if (found != m_switches.end())
        {
            order.emplace_back((std::size_t)(found - m_switches.begin()));
        }
    }

    m_list->set_order(order);

    bool can_order{};
    for (auto &&[effect, check_box, handle] : m_switches)
    {
        bool is_off   = m_values.is_off[effect];
        bool is_added = m_original.values.added[effect] != ProcessorType::None;
        bool is_moved = m_values.order[effect] != effect;
        check_box->setTitle(mark_name(effect_name(m_original.types[effect]), is_off || is_added || is_moved).c_str());
        check_box->setValue(is_off ? 0.0f : 1.0f);
        check_box->invalid();
        set_enabled(check_box, !m_is_locked);
        if (handle != nullptr)
        {
            set_enabled(handle, !m_is_locked);
            can_order = !m_is_locked;
        }
    }

    m_list->set_locked(!can_order);

    for (auto &&[effect, button] : m_remove_buttons)
    {
        set_enabled(button, !m_is_locked);
    }

    if (m_add_button != nullptr)
    {
        set_enabled(m_add_button, !m_is_locked && m_switches.size() < m_preset.limit);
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
        auto own    = m_original.values.processors[row.effect][row.knob.value];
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

void PresetList::fit_scroll_view(double position)
{
    auto *view = find_scroll_view(*this);
    if (view != nullptr)
    {
        view->set_content_height(getHeight(), position);
    }
}

} // namespace source_dsp
