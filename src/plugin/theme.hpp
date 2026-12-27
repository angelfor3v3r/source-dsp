#pragma once

#include <vstgui/lib/ccolor.h>

#include <array>
#include <cstdint>
#include <span>
#include <utility>

namespace source_dsp
{

// The number is saved for the Windows user, so only add new ones at the end.
enum class ThemeId : std::uint8_t
{
    Steam = 0,
    Source,
};

struct BorderColors
{
    VSTGUI::CColor light{};
    VSTGUI::CColor dark{};
};

// How the editor looks. A few controls also have a different shape in the Source theme.
struct Theme
{
    ThemeId     id{};
    const char *name{};

    // The window and its buttons, and the boxes on it.
    VSTGUI::CColor window_background{};
    VSTGUI::CColor box_background{};
    VSTGUI::CColor dark_box_background{};
    BorderColors   border{};
    VSTGUI::CColor focus_border{};

    VSTGUI::CColor text{};
    VSTGUI::CColor bright_text{};
    VSTGUI::CColor dim_text{};
    VSTGUI::CColor button_text{};
    VSTGUI::CColor tab_text{};
    VSTGUI::CColor open_tab_text{};
    VSTGUI::CColor checked_text{};
    VSTGUI::CColor status_text{};

    // For things that are off. The shadow makes their text look pressed into the window.
    VSTGUI::CColor disabled_text{};
    VSTGUI::CColor disabled_shadow{};
    VSTGUI::CColor disabled_mark{};
    VSTGUI::CColor disabled_check_background{};

    // The boxes with a value in them.
    VSTGUI::CColor field_background{};
    VSTGUI::CColor disabled_field_background{};
    BorderColors   field_border{};
    VSTGUI::CColor value_text{};
    VSTGUI::CColor disabled_value_text{};

    VSTGUI::CColor scroll_background{};
    VSTGUI::CColor scroll_handle{};
    VSTGUI::CColor scroll_arrow{};
    BorderColors   scroll_border{};

    // Only the Source theme's sliders have these.
    VSTGUI::CColor track{};
    BorderColors   track_border{};
    VSTGUI::CColor knob{};
    BorderColors   knob_border{};
    VSTGUI::CColor tick{};

    VSTGUI::CColor menu_background{};
    VSTGUI::CColor menu_text{};
    VSTGUI::CColor menu_selection{};
    VSTGUI::CColor menu_selected_text{};
    VSTGUI::CColor menu_heading_background{};
    VSTGUI::CColor menu_heading_text{};
    VSTGUI::CColor tooltip_background{};
    VSTGUI::CColor tooltip_text{};

    // The display's lines and bars, and the spectrogram's colors from quiet to loud. The first one is also the background.
    VSTGUI::CColor                                  accent{};
    std::array<std::pair<float, VSTGUI::CColor>, 5> heat{};
};

// In the order of the menu. The first one is the default.
std::span<const Theme> themes();

} // namespace source_dsp
