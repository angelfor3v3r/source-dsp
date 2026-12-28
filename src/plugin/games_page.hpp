#pragma once

#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/controls/ctextlabel.h>
#include <vstgui/lib/controls/icontrollistener.h>
#include <vstgui/lib/cviewcontainer.h>

#include <cstdint>
#include <functional>
#include <vector>

namespace source_dsp
{

struct Theme;

// Lists every game that the plugin can use and where its files come from, with a check box that hides its presets in the menu. It never changes a
// game or a Steam account, and only opens pages in Steam.
class GamesPage final : public VSTGUI::CViewContainer,
                        public VSTGUI::IControlListener
{
public:
    // `on_hide` gets the new hidden games when a check box is clicked. They have one bit for each `PresetGame`.
    GamesPage(const Theme &theme, std::function<void(std::uint32_t)> on_hide);

    // Looks for the games again.
    void refresh(std::uint32_t hidden_games);

    void valueChanged(VSTGUI::CControl *control) override;

private:
    struct Row
    {
        std::uint32_t app_id{};

        // Whose presets its check box hides, with one bit for each `PresetGame`. It's 0 without a check box.
        std::uint32_t games{};

        VSTGUI::CCheckBox   *check_box{};
        VSTGUI::CTextLabel  *use{};
        VSTGUI::CTextLabel  *owner{};
        VSTGUI::CTextLabel  *state{};
        VSTGUI::CTextButton *steam_button{};
        bool                 is_owned{};
    };

    std::function<void(std::uint32_t)> m_on_hide{};
    std::uint32_t                      m_hidden_games{};
    std::vector<Row>                   m_rows{};
    VSTGUI::CTextLabel                *m_note{};
};

} // namespace source_dsp
