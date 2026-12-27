#pragma once

#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/controls/ctextlabel.h>
#include <vstgui/lib/controls/icontrollistener.h>
#include <vstgui/lib/cviewcontainer.h>

#include <cstdint>
#include <vector>

namespace source_dsp
{

struct Theme;

// Lists every game that the plugin can use and where its files come from. It never changes a game or a Steam account, and only opens pages in Steam.
class GamesPage final : public VSTGUI::CViewContainer,
                        public VSTGUI::IControlListener
{
public:
    explicit GamesPage(const Theme &theme);

    // Looks for the games again.
    void refresh();

    void valueChanged(VSTGUI::CControl *control) override;

private:
    struct Row
    {
        std::uint32_t        app_id{};
        VSTGUI::CTextLabel  *owner{};
        VSTGUI::CTextLabel  *state{};
        VSTGUI::CTextButton *steam_button{};
        bool                 is_owned{};
    };

    std::vector<Row>    m_rows{};
    VSTGUI::CTextLabel *m_note{};
};

} // namespace source_dsp
