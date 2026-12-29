#pragma once

#include "drag_list.hpp"
#include "effect/preset_values.hpp"
#include "engine/engine.hpp"
#include "parameters.hpp"

#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/controls/coptionmenu.h>
#include <vstgui/lib/controls/cslider.h>
#include <vstgui/lib/controls/ctextedit.h>
#include <vstgui/lib/controls/ctextlabel.h>
#include <vstgui/lib/controls/icontrollistener.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/cviewcontainer.h>
#include <vstgui/lib/cvstguitimer.h>
#include <vstgui/lib/vstguibase.h>

#include <cstddef>
#include <functional>
#include <vector>

namespace source_dsp
{

struct CatalogPreset;
struct Theme;

// The chosen preset's effects and their knobs. These aren't parameters, since every preset has different ones.
class PresetList final : public VSTGUI::CViewContainer,
                         public VSTGUI::IControlListener
{
public:
    // `on_edit` gets `true` when an edit starts, such as a drag, and `false` when it's over. `on_change` can come many times in between.
    PresetList(const Theme &theme, std::function<void(const PresetChange &)> on_change, std::function<void(bool)> on_edit);

    // Takes a copy of the values, since closing a text box here can change the ones that the caller has.
    void show(std::size_t slot, const CatalogPreset &preset, PresetValues values, bool is_locked);

    bool attached(VSTGUI::CView *parent) override;
    void controlBeginEdit(VSTGUI::CControl *control) override;
    void controlEndEdit(VSTGUI::CControl *control) override;
    void valueChanged(VSTGUI::CControl *control) override;

private:
    // A knob has either a slider and a text box, or a menu.
    struct Row
    {
        std::size_t          effect{};
        PresetKnob           knob{};
        VSTGUI::CSlider     *slider{};
        VSTGUI::CTextEdit   *text_box{};
        VSTGUI::COptionMenu *menu{};
        VSTGUI::CTextLabel  *name{};
        VSTGUI::CTextLabel  *unit{};
    };

    // Turns one effect of the preset on or off.
    struct EffectSwitch
    {
        std::size_t        effect{};
        VSTGUI::CCheckBox *check_box{};

        // Null if the effects can't be dragged into another order.
        VSTGUI::CView *handle{};
    };

    // Removes an effect that was added to the preset.
    struct RemoveButton
    {
        std::size_t          effect{};
        VSTGUI::CTextButton *button{};
    };

    void set_values(const PresetValues &values);
    void change_values(const PresetValues &values);
    void change_order(const DragList::Order &rows);
    void open_add_menu();
    void close_text_box();
    void add_rows();

    // Adds everything that belongs to one effect, and returns its height.
    double add_section(std::size_t effect, bool has_handle);

    void add_switch(VSTGUI::CViewContainer &section, std::size_t effect, bool has_handle);
    void add_knob(VSTGUI::CViewContainer &section, std::size_t effect, const PresetKnob &knob, double top);
    void show_values();
    void finish_edit();

    // The scroll view only knows its new height once this is in it.
    void fit_scroll_view(double position = 0.0);

    const Theme                              &m_theme;
    std::function<void(const PresetChange &)> m_on_change{};
    std::function<void(bool)>                 m_on_edit{};
    std::vector<Row>                          m_rows{};
    std::vector<EffectSwitch>                 m_switches{};
    std::vector<RemoveButton>                 m_remove_buttons{};
    VSTGUI::CTextButton                      *m_add_button{};
    DragList                                 *m_list{};
    EnginePreset                              m_preset{};

    // The preset with its added effects, and the values that Ctrl+click goes back to.
    EnginePreset m_original{};

    // Clicking a button can add or remove rows, but that button is still in use then. This changes them right after.
    VSTGUI::SharedPointer<VSTGUI::CVSTGUITimer> m_rows_timer{};

    PresetValues m_values{};
    std::size_t  m_slot{};
    bool         m_is_locked{};
    bool         m_is_editing{};
};

} // namespace source_dsp
