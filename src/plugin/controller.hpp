#pragma once

#include "effect/effect_order.hpp"
#include "effect/preset_values.hpp"
#include "engine/engine.hpp"
#include "history.hpp"
#include "parameters.hpp"
#include "user_presets.hpp"

#include <base/source/fobject.h>
#include <pluginterfaces/base/fplatform.h>
#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivstdataexchange.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstmessage.h>
#include <pluginterfaces/vst/vsttypes.h>
#include <public.sdk/source/vst/utility/dataexchange.h>
#include <public.sdk/source/vst/vsteditcontroller.h>
#include <public.sdk/source/vst/vstparameters.h>
#include <vstgui/lib/cframe.h>
#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/controls/coptionmenu.h>
#include <vstgui/lib/controls/ctextlabel.h>
#include <vstgui/lib/controls/icontrollistener.h>
#include <vstgui/lib/controls/ioptionmenulistener.h>
#include <vstgui/lib/cpoint.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/cvstguitimer.h>
#include <vstgui/lib/events.h>
#include <vstgui/lib/vstguibase.h>
#include <vstgui/plugin-bindings/vst3editor.h>
#include <vstgui/uidescription/icontroller.h>
#include <vstgui/uidescription/iuidescription.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace source_dsp
{

class Catalog;
class DisplayView;
class DragList;
class GamesPage;
class PresetList;
enum class VoiceCodec : std::uint8_t;
class VoiceCodecs;
struct Switch;
struct Theme;
enum class DisplayMode : std::uint8_t;

// `menu_theme.hpp` includes `Windows.h`, which breaks VSTGUI's headers when it comes first.
class MenuTheme;

// Holds the message that the editor shows, which `update_status` picks.
class StatusParameter final : public Steinberg::Vst::Parameter
{
public:
    StatusParameter();

    void set_message(const Steinberg::char8 *message);

    void PLUGIN_API toString(Steinberg::Vst::ParamValue normalized, Steinberg::Vst::String128 string) const override;

private:
    Steinberg::Vst::String128 m_message{};
};

class Controller final : public Steinberg::Vst::EditController,
                         public Steinberg::Vst::IDataExchangeReceiver,
                         public VSTGUI::VST3EditorDelegate,
                         public VSTGUI::IControlListener,
                         public VSTGUI::OptionMenuListenerAdapter,
                         public VSTGUI::IKeyboardHook
{
public:
    Controller();
    ~Controller() override;

    static Steinberg::FUnknown *create(void *) { return (Steinberg::Vst::IEditController *)new Controller{}; }

    Steinberg::tresult PLUGIN_API    initialize(Steinberg::FUnknown *context) override;
    Steinberg::tresult PLUGIN_API    setComponentState(Steinberg::IBStream *stream) override;
    Steinberg::IPlugView *PLUGIN_API createView(Steinberg::FIDString name) override;
    Steinberg::tresult PLUGIN_API    setParamNormalized(Steinberg::Vst::ParamID parameter, Steinberg::Vst::ParamValue value) override;
    Steinberg::tresult               receiveText(const Steinberg::char8 *text) override;
    Steinberg::tresult PLUGIN_API    notify(Steinberg::Vst::IMessage *message) override;

    // Every edit from the editor goes through these, so they're where the undo history comes from.
    Steinberg::tresult beginEdit(Steinberg::Vst::ParamID parameter) override;
    Steinberg::tresult performEdit(Steinberg::Vst::ParamID parameter, Steinberg::Vst::ParamValue value) override;
    Steinberg::tresult endEdit(Steinberg::Vst::ParamID parameter) override;
    Steinberg::tresult startGroupEdit() override;
    Steinberg::tresult finishGroupEdit() override;

    // The processor's sound for the display.
    void PLUGIN_API queueOpened(Steinberg::Vst::DataExchangeUserContextID, Steinberg::uint32, Steinberg::TBool &is_on_background_thread) override;
    void PLUGIN_API queueClosed(Steinberg::Vst::DataExchangeUserContextID) override {}
    void PLUGIN_API onDataExchangeBlocksReceived(
        Steinberg::Vst::DataExchangeUserContextID,
        Steinberg::uint32                  block_count,
        Steinberg::Vst::DataExchangeBlock *blocks,
        Steinberg::TBool                   is_on_background_thread
    ) override;

    VSTGUI::CView *createCustomView(
        VSTGUI::UTF8StringPtr name, const VSTGUI::UIAttributes &attributes, const VSTGUI::IUIDescription *description, VSTGUI::VST3Editor *editor
    ) override;
    VSTGUI::CView *verifyView(
        VSTGUI::CView *view, const VSTGUI::UIAttributes &attributes, const VSTGUI::IUIDescription *description, VSTGUI::VST3Editor *editor
    ) override;
    void didOpen(VSTGUI::VST3Editor *editor) override;
    void willClose(VSTGUI::VST3Editor *editor) override;

    // The preset menu reports here for both clicks and arrow keys, and so do the theme, size and display menus and the buttons with an action.
    void valueChanged(VSTGUI::CControl *control) override;

    // Reads the user's presets again before the preset menu opens, since the files can change at any time.
    void onOptionMenuPrePopup(VSTGUI::COptionMenu *menu) override;

    // Picks the preset here, because VSTGUI only tells `valueChanged` about the main menu and not its submenus.
    bool onOptionMenuSetPopupResult(VSTGUI::COptionMenu *menu, VSTGUI::COptionMenu *selected_menu, std::int32_t index) override;

    // Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z.
    void onKeyboardEvent(VSTGUI::KeyboardEvent &event, VSTGUI::CFrame *frame) override;

    DEFINE_INTERFACES
    DEF_INTERFACE(Steinberg::Vst::IDataExchangeReceiver)
    END_DEFINE_INTERFACES(Steinberg::Vst::EditController)
    REFCOUNT_METHODS(Steinberg::Vst::EditController)

private:
    // A view that's only shown in one case, such as `ping-pong`.
    struct ConditionalView
    {
        VSTGUI::CView *view{};
        std::string    condition{};
    };

    // A button that does something instead of changing a parameter, such as `next-preset`.
    struct ActionButton
    {
        VSTGUI::CControl *button{};
        std::string       action{};
    };

    // Controls that are locked while something is off.
    struct DimmedView
    {
        VSTGUI::CView *view{};
        const Switch  *found_switch{};
    };

    void        edit(Steinberg::Vst::ParamID parameter, double value);
    void        edit_normalized(Steinberg::Vst::ParamID parameter, double value);
    void        edit_order(const EffectOrder &order);
    std::size_t preset_slot();

    // Sorts by game and name, with the user's own presets at the end. Only the menu is sorted, since hosts store the slots.
    void fill_preset_menu();

    // The user's presets come after the slots, so theirs start at `PRESET_SLOT_COUNT`. Hosts only see the game's preset they're based on.
    void pick_preset(std::size_t entry);

    // Asks for a name, and saves the changed preset as a file.
    void save_preset();

    std::string user_label(const UserPreset &preset) const noexcept;

    // The chosen one's number for `pick_preset`.
    std::size_t preset_entry();

    // Returns the user's preset that has the same values as this slot does now, or `nullptr`.
    UserPreset *find_user_preset(std::size_t slot);

    // Goes through the menu in its own order, skips the headings and wraps around.
    void step_preset(std::int32_t direction);

    void edit_preset(const PresetChange &change);
    void send_preset(const PresetChange &change);
    void send_switch(const char *message_id, bool is_on);

    // Plays and shows the preset without the changes, until something else changes.
    void set_comparing(bool is_comparing);

    // Shows the list of games instead of the panels.
    void open_games_page(bool is_open);

    void begin_step() noexcept;
    void end_step();
    void undo();
    void redo();

    // The host sees this as a normal edit, so its own undo and automation stay right.
    void apply_step(const HistoryStep &step, double HistoryStep::Parameter::*value, PresetValues HistoryStep::Preset::*values);

    // Puts a `*` after the name of a preset with changes that aren't saved as one of the user's own.
    std::string mark_preset(std::size_t slot, std::string text);
    void        mark_preset_menu();

    // The first click only asks, and the second one resets.
    void click_reset();
    void stop_asking_to_reset();

    void update_views();
    void update_status();

    // Hosts open the editor after the plugin has loaded, so the countdown starts once it's open.
    void show_load_time();

    void report_voice();

    // Shows or hides the display, and makes the window fit.
    void apply_display_mode();

    // The parts of opening and closing the editor that changing the theme does too.
    void start_views();
    void forget_views();

    // Makes all of the views again with the new theme.
    void rebuild_editor();

    bool is_on(const Switch &found_switch);

    VoiceCodec voice_codec();
    bool       has_voice_codec();

    std::shared_ptr<Catalog>     m_catalog{};
    std::shared_ptr<VoiceCodecs> m_voice_codecs{};

    // What the processor said, and what's wrong with the project's preset.
    std::string m_processor_message{};
    std::string m_preset_message{};

    // The presets whose values were changed. The processor has these too, and it's the one that saves them.
    std::vector<PresetEdit> m_edits{};

    std::vector<UserPreset>                     m_user_presets{};
    VSTGUI::SharedPointer<VSTGUI::CVSTGUITimer> m_save_timer{};

    // The one that was picked or saved last.
    std::filesystem::path m_user_preset_path{};

    // Everything in the preset menu in its order, for the buttons next to it.
    std::vector<std::size_t> m_preset_entries{};

    bool m_is_preset_tab_open{};
    bool m_is_games_page_open{};
    bool m_is_comparing{};

    History m_history{};
    bool    m_is_applying_step{};

    // This goes away on its own a while after the editor opens.
    std::string                                 m_load_message{};
    VSTGUI::SharedPointer<VSTGUI::CVSTGUITimer> m_load_timer{};

    // The reset button asks until this runs out.
    VSTGUI::SharedPointer<VSTGUI::CVSTGUITimer> m_reset_timer{};

    VSTGUI::CTextButton                  *m_reset_button{};
    std::chrono::steady_clock::time_point m_reset_click{};
    bool                                  m_is_asking_to_reset{};

    StatusParameter     *m_status{};
    VSTGUI::VST3Editor  *m_editor{};
    VSTGUI::COptionMenu *m_preset_menu{};
    VSTGUI::COptionMenu *m_theme_menu{};
    VSTGUI::COptionMenu *m_size_menu{};
    VSTGUI::COptionMenu *m_display_menu{};
    DisplayView         *m_display_view{};
    DragList            *m_effects_list{};
    PresetList          *m_preset_list{};
    GamesPage           *m_games_page{};

    // What's picked on the right side, for the rows in the list.
    VSTGUI::CTextLabel *m_preset_name{};
    VSTGUI::CTextLabel *m_delay_name{};

    VSTGUI::CView *m_status_label{};

    const Theme                                *m_theme{};
    VSTGUI::SharedPointer<VSTGUI::CVSTGUITimer> m_theme_timer{};

    DisplayMode                  m_display_mode{};
    VSTGUI::CPoint               m_full_size{};
    std::unique_ptr<MenuTheme>   m_menu_theme{};
    std::vector<DimmedView>      m_dimmed_views{};
    std::vector<ConditionalView> m_conditional_views{};
    std::vector<ActionButton>    m_action_buttons{};

    Steinberg::Vst::DataExchangeReceiverHandler m_display_receiver{this};
};

} // namespace source_dsp
