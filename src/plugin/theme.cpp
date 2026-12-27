#include "theme.hpp"

#include <vstgui/lib/ccolor.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace source_dsp
{

namespace
{

constexpr VSTGUI::CColor WHITE{255, 255, 255};
constexpr VSTGUI::CColor BLACK{0, 0, 0};

// Inspired by the green Steam client from 2003.
Theme make_steam_theme()
{
    constexpr VSTGUI::CColor CONTROL_BACKGROUND{76, 88, 68};
    constexpr VSTGUI::CColor SCROLL_BACKGROUND{90, 106, 80};
    constexpr VSTGUI::CColor WINDOW_BACKGROUND{62, 70, 55};
    constexpr VSTGUI::CColor SELECTION_BACKGROUND{149, 136, 49};
    constexpr VSTGUI::CColor TEXT{216, 222, 211};
    constexpr VSTGUI::CColor DIM_TEXT{160, 170, 149};
    constexpr VSTGUI::CColor SELECTED_TEXT{196, 181, 80};
    constexpr BorderColors   BORDER{.light = {136, 145, 128}, .dark = {40, 46, 34}};

    // For the bars and values. The second one is for things that are off.
    constexpr VSTGUI::CColor ORANGE{255, 178, 62};
    constexpr VSTGUI::CColor DIM_ORANGE{158, 124, 58};

    return {
        .id                        = ThemeId::Steam,
        .name                      = "Steam 2003",
        .window_background         = CONTROL_BACKGROUND,
        .box_background            = SCROLL_BACKGROUND,
        .dark_box_background       = WINDOW_BACKGROUND,
        .border                    = BORDER,
        .focus_border              = BLACK,
        .text                      = TEXT,
        .bright_text               = WHITE,
        .dim_text                  = DIM_TEXT,
        .button_text               = TEXT,
        .tab_text                  = TEXT,
        .open_tab_text             = SELECTED_TEXT,
        .checked_text              = SELECTED_TEXT,
        .status_text               = ORANGE,
        .disabled_text             = {40, 46, 34},
        .disabled_shadow           = {117, 128, 111},
        .disabled_mark             = SELECTED_TEXT,
        .disabled_check_background = SCROLL_BACKGROUND,
        .field_background          = WINDOW_BACKGROUND,
        .disabled_field_background = CONTROL_BACKGROUND,
        .field_border              = BORDER,
        .value_text                = ORANGE,
        .disabled_value_text       = DIM_ORANGE,
        .scroll_background         = SCROLL_BACKGROUND,
        .scroll_handle             = CONTROL_BACKGROUND,
        .scroll_arrow              = DIM_TEXT,
        .scroll_border             = BORDER,
        .menu_background           = CONTROL_BACKGROUND,
        .menu_text                 = DIM_TEXT,
        .menu_selection            = SELECTION_BACKGROUND,
        .menu_selected_text        = WHITE,
        .menu_heading_background   = WINDOW_BACKGROUND,
        .menu_heading_text         = ORANGE,
        .tooltip_background        = SELECTION_BACKGROUND,
        .tooltip_text              = BLACK,
        .accent                    = ORANGE,
        .heat = {{{0.0f, BORDER.dark}, {0.3f, CONTROL_BACKGROUND}, {0.55f, DIM_ORANGE}, {0.85f, ORANGE}, {1.0f, {255, 246, 224}}}}
    };
}

// Blends see-through colors as light instead of as numbers, which makes half of black over gray a lot brighter.
VSTGUI::CColor blend(const VSTGUI::CColor &color, const VSTGUI::CColor &under)
{
    auto mix = [&](std::uint8_t top, std::uint8_t bottom) noexcept
    {
        auto to_light = [](std::uint8_t value) noexcept
        {
            auto part = value / 255.0;

            return part <= 0.04045 ? part / 12.92 : std::pow((part + 0.055) / 1.055, 2.4);
        };

        auto light = std::lerp(to_light(bottom), to_light(top), color.alpha / 255.0);

        return (std::uint8_t)std::lround((light <= 0.0031308 ? light * 12.92 : std::pow(light, 1.0 / 2.4) * 1.055 - 0.055) * 255.0);
    };

    return {mix(color.red, under.red), mix(color.green, under.green), mix(color.blue, under.blue)};
}

// Inspired by the gray menus in Half-Life 2.
Theme make_source_theme()
{
    constexpr VSTGUI::CColor OFF_WHITE{221, 221, 221};
    constexpr VSTGUI::CColor DULL_WHITE{190, 190, 190};
    constexpr VSTGUI::CColor ORANGE{255, 155, 0};
    constexpr VSTGUI::CColor TRANSPARENT_BLACK{0, 0, 0, 128};
    constexpr VSTGUI::CColor BORDER_BRIGHT{200, 200, 200, 196};
    constexpr VSTGUI::CColor BORDER_DARK{40, 40, 40, 196};
    constexpr VSTGUI::CColor BORDER_SELECTION{0, 0, 0, 196};
    constexpr VSTGUI::CColor FRAME_BACKGROUND{132, 132, 132, 212};
    constexpr VSTGUI::CColor MENU_BACKGROUND{160, 160, 160, 64};
    constexpr VSTGUI::CColor SCROLL_BACKGROUND{255, 255, 255, 64};
    constexpr VSTGUI::CColor TRACK{31, 31, 31};
    constexpr VSTGUI::CColor KNOB{108, 108, 108};

    // There's nothing behind this window that could show through, so blend it with black.
    auto frame       = blend(FRAME_BACKGROUND, BLACK);
    auto field       = blend(TRANSPARENT_BLACK, frame);
    auto scroll      = blend(SCROLL_BACKGROUND, frame);
    auto display     = blend(TRANSPARENT_BLACK, field);
    auto make_border = [&](const VSTGUI::CColor &under)
    { return BorderColors{.light = blend(BORDER_BRIGHT, under), .dark = blend(BORDER_DARK, under)}; };

    // The tooltip's text is solid, since see-through black is hard to read on orange.
    return {
        .id                        = ThemeId::Source,
        .name                      = "Source",
        .window_background         = frame,
        .box_background            = frame,
        .dark_box_background       = frame,
        .border                    = make_border(frame),
        .focus_border              = blend(BORDER_SELECTION, frame),
        .text                      = OFF_WHITE,
        .bright_text               = WHITE,
        .dim_text                  = DULL_WHITE,
        .button_text               = WHITE,
        .tab_text                  = OFF_WHITE,
        .open_tab_text             = WHITE,
        .checked_text              = WHITE,
        .status_text               = WHITE,
        .disabled_text             = {30, 30, 30},
        .disabled_shadow           = {117, 117, 117},
        .disabled_mark             = {130, 130, 130},
        .disabled_check_background = field,
        .field_background          = field,
        .disabled_field_background = frame,
        .field_border              = make_border(field),
        .value_text                = OFF_WHITE,
        .disabled_value_text       = DULL_WHITE,
        .scroll_background         = scroll,
        .scroll_handle             = scroll,
        .scroll_arrow              = WHITE,
        .scroll_border             = make_border(scroll),
        .track                     = TRACK,
        .track_border              = make_border(TRACK),
        .knob                      = KNOB,
        .knob_border               = make_border(KNOB),
        .tick                      = {180, 180, 180},
        .menu_background           = blend(MENU_BACKGROUND, frame),
        .menu_text                 = WHITE,
        .menu_selection            = ORANGE,
        .menu_selected_text        = BLACK,
        .menu_heading_background   = field,
        .menu_heading_text         = ORANGE,
        .tooltip_background        = ORANGE,
        .tooltip_text              = BLACK,
        .accent                    = ORANGE,
        .heat                      = {{{0.0f, display}, {0.3f, {96, 82, 62}}, {0.55f, {168, 108, 24}}, {0.85f, ORANGE}, {1.0f, {255, 240, 212}}}}
    };
}

} // namespace

std::span<const Theme> themes()
{
    static const auto THEMES = std::to_array<Theme>({make_steam_theme(), make_source_theme()});

    return THEMES;
}

} // namespace source_dsp
