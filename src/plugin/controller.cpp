#include "controller.hpp"

#include "display_view.hpp"
#include "drag_list.hpp"
#include "effect/catalog.hpp"
#include "effect/delay.hpp"
#include "effect/effect_order.hpp"
#include "effect/preset_values.hpp"
#include "effect/presets.hpp"
#include "engine/engine.hpp"
#include "engine/voice_codec.hpp"
#include "games_page.hpp"
#include "history.hpp"
#include "menu_theme.hpp"
#include "parameters.hpp"
#include "preset_list.hpp"
#include "processor.hpp"
#include "smooth_scroll_view.hpp"
#include "steam_controls.hpp"
#include "theme.hpp"
#include "user_presets.hpp"
#include "utility.hpp"
#include "version.hpp"

#include <pluginterfaces/base/fplatform.h>
#include <pluginterfaces/base/fstrdefs.h>
#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/base/smartpointer.h>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/vst/ivstdataexchange.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstmessage.h>
#include <pluginterfaces/vst/vsttypes.h>
#include <public.sdk/source/vst/vsteditcontroller.h>
#include <public.sdk/source/vst/vstparameters.h>
#include <vstgui/lib/ccolor.h>
#include <vstgui/lib/cframe.h>
#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/controls/coptionmenu.h>
#include <vstgui/lib/controls/ctextlabel.h>
#include <vstgui/lib/cpoint.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/cvstguitimer.h>
#include <vstgui/lib/events.h>
#include <vstgui/lib/platform/iplatformframe.h>
#include <vstgui/lib/vstguibase.h>
#include <vstgui/lib/vstguifwd.h>
#include <vstgui/plugin-bindings/vst3editor.h>
#include <vstgui/uidescription/iuidescription.h>
#include <vstgui/uidescription/uiattributes.h>
#include <vstgui/uidescription/uidescription.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

// The other Windows headers need this one first.
// clang-format off
#include <Windows.h>
#include <shellapi.h>
// clang-format on

using namespace Steinberg;

namespace source_dsp
{

// The values of `enabled-by` in the layout. Something is off when any of its parameters is 0.
struct Switch
{
    std::string_view            name{};
    std::array<Vst::ParamID, 2> parameters{};
    std::size_t                 parameter_count = 1;
    bool                        needs_voice_codec{};
};

namespace
{

// Shows the same values the processor uses.
class EffectParameter final : public Vst::RangeParameter
{
public:
    using RangeParameter::RangeParameter;

    Vst::ParamValue PLUGIN_API toPlain(Vst::ParamValue normalized) const override { return to_plain(info.id, normalized); }
    Vst::ParamValue PLUGIN_API toNormalized(Vst::ParamValue plain) const override { return std::clamp(to_normalized(info.id, plain), 0.0, 1.0); }

    bool PLUGIN_API fromString(const Vst::TChar *string, Vst::ParamValue &normalized) const override
    {
        // The SDK takes text without a number too, and moves the knob.
        auto  text = convert_text<std::string>(string);
        char *end{};
        auto  plain = std::strtod(text.data(), &end);
        if (end == text.data())
        {
            return false;
        }

        normalized = toNormalized(std::clamp(plain, getMin(), getMax()));

        return std::isfinite(normalized);
    }
};

// Shows steps and ticks like FL Studio does, so a quarter note is `4:00`.
class StepsParameter final : public Vst::RangeParameter
{
public:
    using RangeParameter::RangeParameter;

    void PLUGIN_API toString(Vst::ParamValue normalized, Vst::String128 string) const override
    {
        auto ticks = std::lround(toPlain(normalized));
        copy_text(std::format("{}:{:02}", ticks / TICKS_PER_STEP, ticks % TICKS_PER_STEP), std::span{string, std::size(Vst::String128{})});
    }

    // Takes `4:24` and also plain steps, such as `4.5`.
    bool PLUGIN_API fromString(const Vst::TChar *string, Vst::ParamValue &normalized) const override
    {
        auto  text = convert_text<std::string>(string);
        char *end{};
        auto  ticks = std::strtod(text.data(), &end) * TICKS_PER_STEP;
        if (end == text.data())
        {
            return false;
        }

        if (*end == ':')
        {
            ticks += std::strtod(end + 1, nullptr);
        }

        normalized = toNormalized(std::clamp(ticks, getMin(), getMax()));

        return std::isfinite(normalized);
    }
};

// Shows a side instead of a sign, such as `30L`, and `C` for the center.
class PanParameter final : public Vst::RangeParameter
{
public:
    using RangeParameter::RangeParameter;

    void PLUGIN_API toString(Vst::ParamValue normalized, Vst::String128 string) const override
    {
        auto percent = std::lround(toPlain(normalized));
        auto text    = percent == 0 ? std::string{"C"} : std::format("{}{}", std::abs(percent), percent < 0 ? 'L' : 'R');
        copy_text(text, std::span{string, std::size(Vst::String128{})});
    }

    // Takes `30L`, `C` and also plain numbers, such as `-30`.
    bool PLUGIN_API fromString(const Vst::TChar *string, Vst::ParamValue &normalized) const override
    {
        auto  text = convert_text<std::string>(string);
        char *end{};
        auto  percent = std::strtod(text.data(), &end);
        if (end == text.data() && text.find_first_of("cC") == std::string::npos)
        {
            return false;
        }

        if (text.find_first_of("lL") != std::string::npos)
        {
            percent = -std::abs(percent);
        }

        normalized = toNormalized(std::clamp(percent, getMin(), getMax()));

        return std::isfinite(normalized);
    }
};

struct Note
{
    const char *name{};
    double      ticks{};
};

constexpr auto NOTES = std::to_array<Note>({
    {.name = "1 bar", .ticks = 768},
    {.name = "1/2 dotted", .ticks = 576},
    {.name = "1/2", .ticks = 384},
    {.name = "1/2 triplet", .ticks = 256},
    {.name = "1/4 dotted", .ticks = 288},
    {.name = "1/4", .ticks = 192},
    {.name = "1/4 triplet", .ticks = 128},
    {.name = "1/8 dotted", .ticks = 144},
    {.name = "1/8", .ticks = 96},
    {.name = "1/8 triplet", .ticks = 64},
    {.name = "1/16 dotted", .ticks = 72},
    {.name = "1/16", .ticks = 48},
    {.name = "1/16 triplet", .ticks = 32},
});

// How big the editor can be, in percent.
constexpr auto EDITOR_SIZES = std::to_array<DWORD>({100, 125, 150, 175, 200});

struct DisplayChoice
{
    const char *name{};
    DisplayMode mode{};
};

// In the order of the menu.
constexpr auto DISPLAY_CHOICES = std::to_array<DisplayChoice>({
    {.name = "Off", .mode = DisplayMode::Off},
    {.name = "Spectrogram", .mode = DisplayMode::Spectrogram},
    {.name = "Spectrum", .mode = DisplayMode::Spectrum},
    {.name = "Oscilloscope", .mode = DisplayMode::Oscilloscope},
    {.name = "Vectorscope", .mode = DisplayMode::Vectorscope},
});

// How much shorter the editor is without the display.
constexpr auto DISPLAY_OFF_HEIGHT = 96.0;

// How long the load time stays at the top.
constexpr std::uint32_t LOAD_TIME_MILLISECONDS = 10000;

// How long the reset button waits for the second click.
constexpr std::uint32_t RESET_MILLISECONDS = 2000;

constexpr auto RESET_TITLE    = "Reset";
constexpr auto RESET_QUESTION = "Are you sure?";

constexpr auto KOFI_URL = "https://ko-fi.com/angelfor3v3r";

// These are saved for the Windows user, so they're the same in every project.
constexpr auto SETTINGS_KEY      = L"Software\\source-dsp";
constexpr auto EDITOR_SIZE_NAME  = L"EditorSize";
constexpr auto DISPLAY_MODE_NAME = L"DisplayMode";
constexpr auto THEME_NAME        = L"Theme";

// One bit for each `PresetGame` that the menu leaves out.
constexpr auto HIDDEN_GAMES_NAME = L"HiddenGames";

// Returns 0 when it was never saved.
auto load_setting(const wchar_t *name) noexcept
{
    DWORD value{};
    DWORD byte_count = sizeof(value);
    auto  result     = RegGetValue(HKEY_CURRENT_USER, SETTINGS_KEY, name, RRF_RT_REG_DWORD, nullptr, &value, &byte_count);

    return result == ERROR_SUCCESS ? value : 0;
}

void save_setting(const wchar_t *name, DWORD value) noexcept
{
    RegSetKeyValue(HKEY_CURRENT_USER, SETTINGS_KEY, name, REG_DWORD, &value, sizeof(value));
}

auto load_editor_size()
{
    auto size = load_setting(EDITOR_SIZE_NAME);

    return std::ranges::contains(EDITOR_SIZES, size) ? size : EDITOR_SIZES.front();
}

auto load_display_mode()
{
    auto mode = (DisplayMode)load_setting(DISPLAY_MODE_NAME);

    return std::ranges::contains(DISPLAY_CHOICES, mode, &DisplayChoice::mode) ? mode : DisplayMode::Spectrogram;
}

auto &load_theme()
{
    auto theme = std::ranges::find(themes(), (ThemeId)load_setting(THEME_NAME), &Theme::id);

    return theme != themes().end() ? *theme : themes().front();
}

// VSTGUI only lets the editor itself make its views again.
class Editor final : public VSTGUI::VST3Editor
{
public:
    using VST3Editor::requestRecreateView;
    using VST3Editor::VST3Editor;
};

// The layout has the default theme's colors.
void set_layout_colors(VSTGUI::VST3Editor *editor, const Theme &theme)
{
    auto *layout = editor->getUIDescription();
    layout->changeColor("background", theme.window_background);
    layout->changeColor("text", theme.text);
    layout->changeColor("bright-text", theme.bright_text);
    layout->changeColor("dim-text", theme.dim_text);
    layout->changeColor("status-text", theme.status_text);
}

constexpr auto SWITCHES = std::to_array<Switch>({
    // The first preset is `None`.
    {.name = "preset", .parameters = {Parameter::PresetIndex}},
    {.name = "delay", .parameters = {Parameter::DelayType}},
    {.name = "position", .parameters = {Parameter::PositionMode}},
    // The distance only changes the preset.
    {.name = "position-room", .parameters = {Parameter::PositionMode, Parameter::PresetIndex}, .parameter_count = 2},
    {.name = "quality", .parameters = {Parameter::QualityOn}},
    {.name = "distortion", .parameters = {Parameter::DistortionOn}},
    {.name = "pitch", .parameters = {Parameter::PitchOn}},
    {.name = "chorus", .parameters = {Parameter::ChorusOn}},
    {.name = "reverb", .parameters = {Parameter::ReverbOn}},
    {.name = "gate", .parameters = {Parameter::GateOn}},
    {.name = "filter", .parameters = {Parameter::FilterOn}},
    {.name = "tremolo", .parameters = {Parameter::TremoloOn}},
    {.name = "diffuse", .parameters = {Parameter::DiffuseOn}},
    {.name = "voice", .parameters = {Parameter::VoiceOn}},
    {.name = "voice-knobs", .parameters = {Parameter::VoiceOn}, .parameter_count = 1, .needs_voice_codec = true},
});

} // namespace

StatusParameter::StatusParameter() :
    Vst::Parameter{STR16("Status"), STATUS_PARAMETER, nullptr, 0.0, 0, Vst::ParameterInfo::kIsReadOnly | Vst::ParameterInfo::kIsHidden}
{}

void StatusParameter::set_message(const char8 *message)
{
    copy_text(message, m_message);
    changed();
}

void PLUGIN_API StatusParameter::toString(Vst::ParamValue, Vst::String128 string) const
{
    std::ranges::copy(m_message, string);
}

tresult PLUGIN_API Controller::initialize(FUnknown *context)
{
    auto result = EditController::initialize(context);
    if (result != kResultOk)
    {
        return result;
    }

    auto add_range = [this](const Vst::TChar *title, Parameter parameter, const Vst::TChar *unit, int32 precision)
    {
        auto &range           = PARAMETER_RANGES[parameter];
        auto *range_parameter = new EffectParameter{title, parameter, unit, range.minimum, range.maximum, range.initial};
        range_parameter->setPrecision(precision);
        range_parameter->getInfo().defaultNormalizedValue = to_normalized(parameter, range.initial);
        range_parameter->setNormalized(range_parameter->getInfo().defaultNormalizedValue);
        parameters.addParameter(range_parameter);
    };

    auto add_list = [this](const Vst::TChar *title, Parameter parameter, std::initializer_list<const Vst::TChar *> names)
    {
        auto *list = new Vst::StringListParameter{title, parameter};
        for (auto &&name : names)
        {
            list->appendString(name);
        }

        list->getInfo().defaultNormalizedValue = to_normalized(parameter, PARAMETER_RANGES[parameter].initial);
        list->setNormalized(list->getInfo().defaultNormalizedValue);
        parameters.addParameter(list);
    };

    auto *presets  = new Vst::StringListParameter{STR16("Preset"), Parameter::PresetIndex};
    m_catalog      = Catalog::shared();
    m_voice_codecs = VoiceCodecs::shared();
    for (std::size_t i{}; i < PRESET_SLOT_COUNT; ++i)
    {
        auto label = m_catalog->label(i);
        presets->appendString(convert_text<std::u16string>(label.empty() ? "Unused" : label).c_str());
    }

    parameters.addParameter(presets);
    add_range(STR16("Input"), Parameter::InputGain, STR16("dB"), 1);
    add_range(STR16("Mix"), Parameter::Mix, STR16("%"), 0);
    add_range(STR16("Output"), Parameter::OutputGain, STR16("dB"), 1);

    add_list(STR16("Delay"), Parameter::DelayType, {STR16("Off"), STR16("Standard"), STR16("Ping-Pong")});
    add_range(STR16("Delay Time"), Parameter::DelayTime, STR16("ms"), 0);
    add_range(STR16("Delay Feedback"), Parameter::DelayFeedback, STR16("%"), 0);
    add_range(STR16("Delay Tone"), Parameter::DelayTone, STR16("Hz"), 0);

    parameters.addParameter(STR16("Bypass"), nullptr, 1, 0.0, Vst::ParameterInfo::kCanAutomate | Vst::ParameterInfo::kIsBypass, Parameter::Bypass);

    add_list(STR16("Delay Filter"), Parameter::DelayFilterType, {STR16("Off"), STR16("Lowpass"), STR16("Highpass"), STR16("Bandpass")});
    parameters.addParameter(STR16("Delay Tempo Sync"), nullptr, 1, 0.0, Vst::ParameterInfo::kCanAutomate, Parameter::DelaySync);

    auto &steps = PARAMETER_RANGES[Parameter::DelaySteps];
    parameters.addParameter(new StepsParameter{
        STR16("Delay Steps"), Parameter::DelaySteps, nullptr, steps.minimum, steps.maximum, steps.initial, (int32)(steps.maximum - steps.minimum)
    });

    auto add_pan = [&](const Vst::TChar *title, Vst::ParamID parameter)
    {
        auto &range = PARAMETER_RANGES[parameter];
        parameters.addParameter(new PanParameter{title, parameter, nullptr, range.minimum, range.maximum, range.initial});
    };

    add_pan(STR16("Delay Ping-Pong Pan"), Parameter::DelayPingPongPan);
    add_pan(STR16("Delay Pan"), Parameter::DelayPan);

    add_list(STR16("Quality Rate"), Parameter::QualityRate, {STR16("11025 Hz"), STR16("22050 Hz"), STR16("44100 Hz")});

    add_range(STR16("Delay Sample Rate"), Parameter::DelaySampleRate, STR16("Hz"), 0);
    add_range(STR16("Delay Bits"), Parameter::DelayBits, nullptr, 0);

    auto add_switch = [this](const Vst::TChar *title, Parameter parameter)
    { parameters.addParameter(title, nullptr, 1, PARAMETER_RANGES[parameter].initial, Vst::ParameterInfo::kCanAutomate, parameter); };

    add_switch(STR16("Distortion"), Parameter::DistortionOn);
    add_range(STR16("Distortion Drive"), Parameter::DistortionDrive, STR16("dB"), 1);
    add_range(STR16("Distortion Mix"), Parameter::DistortionMix, STR16("%"), 0);

    add_switch(STR16("Pitch"), Parameter::PitchOn);
    add_range(STR16("Pitch Shift"), Parameter::PitchShift, STR16("semitones"), 1);
    add_range(STR16("Pitch Slice"), Parameter::PitchSlice, STR16("ms"), 0);

    add_switch(STR16("Chorus"), Parameter::ChorusOn);
    add_range(STR16("Chorus Rate"), Parameter::ChorusRate, STR16("Hz"), 2);
    add_range(STR16("Chorus Mix"), Parameter::ChorusMix, STR16("%"), 0);

    add_switch(STR16("Reverb"), Parameter::ReverbOn);
    add_range(STR16("Reverb Size"), Parameter::ReverbSize, STR16("ms"), 0);
    add_range(STR16("Reverb Decay"), Parameter::ReverbDecay, STR16("%"), 0);
    add_range(STR16("Reverb Tone"), Parameter::ReverbTone, STR16("Hz"), 0);
    add_range(STR16("Reverb Mix"), Parameter::ReverbMix, STR16("%"), 0);

    add_range(STR16("Delay Diffuse"), Parameter::DelayDiffusion, STR16("%"), 0);
    add_range(STR16("Delay Chorus"), Parameter::DelayChorus, STR16("%"), 0);
    add_range(STR16("Delay Drive"), Parameter::DelayDrive, STR16("dB"), 1);

    add_list(STR16("Position"), Parameter::PositionMode, {STR16("Off"), STR16("Speakers"), STR16("Headphones")});
    add_range(STR16("Position Angle"), Parameter::PositionAngle, STR16("degrees"), 0);
    add_range(STR16("Position Distance"), Parameter::PositionDistance, STR16("units"), 0);
    add_range(STR16("Position Loudness"), Parameter::PositionLoudness, STR16("dB"), 0);

    add_range(STR16("Delay Mix"), Parameter::DelayMix, STR16("%"), 0);

    add_switch(STR16("Quality"), Parameter::QualityOn);
    add_range(STR16("Quality Bits"), Parameter::QualityBits, nullptr, 0);
    add_switch(STR16("Quality Mono"), Parameter::QualityMono);

    add_switch(STR16("Gate"), Parameter::GateOn);
    add_range(STR16("Gate Threshold"), Parameter::GateThreshold, STR16("dB"), 1);
    add_range(STR16("Gate Attack"), Parameter::GateAttack, STR16("ms"), 0);
    add_range(STR16("Gate Release"), Parameter::GateRelease, STR16("ms"), 0);

    add_switch(STR16("Filter"), Parameter::FilterOn);
    add_list(STR16("Filter Type"), Parameter::FilterType, {STR16("Lowpass"), STR16("Highpass"), STR16("Bandpass")});
    add_range(STR16("Filter Cutoff"), Parameter::FilterCutoff, STR16("Hz"), 0);
    add_list(STR16("Filter Slope"), Parameter::FilterSlope, {STR16("6 dB"), STR16("12 dB"), STR16("18 dB"), STR16("24 dB")});

    add_switch(STR16("Tremolo"), Parameter::TremoloOn);
    add_list(STR16("Tremolo Wave"), Parameter::TremoloWave, {STR16("Sine"), STR16("Triangle"), STR16("Square"), STR16("Saw")});
    add_range(STR16("Tremolo Rate"), Parameter::TremoloRate, STR16("Hz"), 1);
    add_range(STR16("Tremolo Depth"), Parameter::TremoloDepth, STR16("%"), 0);

    add_switch(STR16("Position Room"), Parameter::PositionRoom);

    add_switch(STR16("Diffuse"), Parameter::DiffuseOn);
    add_range(STR16("Diffuse Size"), Parameter::DiffuseSize, STR16("%"), 0);
    add_range(STR16("Diffuse Mix"), Parameter::DiffuseMix, STR16("%"), 0);

    add_switch(STR16("Voice"), Parameter::VoiceOn);
    add_list(STR16("Voice Codec"), Parameter::VoiceCodecType, {STR16("CELT (Source)"), STR16("Speex (GMod)")});
    add_range(STR16("Voice Bitrate"), Parameter::VoiceBitrate, STR16("kbps"), 1);
    add_list(STR16("Voice Rate"), Parameter::VoiceRate, {STR16("11025 Hz"), STR16("22050 Hz")});
    add_list(
        STR16("Voice Speex Bitrate"),
        Parameter::VoiceSpeexBitrate,
        {STR16("2.4 kbps"), STR16("6 kbps"), STR16("8 kbps"), STR16("11.2 kbps"), STR16("15.2 kbps")}
    );
    add_range(STR16("Voice Packet Loss"), Parameter::VoicePacketLoss, STR16("%"), 0);

    add_range(STR16("Seed"), Parameter::Seed, nullptr, 0);

    // In the order of `EffectStep`.
    constexpr std::array PLACE_TITLES{
        STR16("Quality Place"),
        STR16("Voice Place"),
        STR16("Gate Place"),
        STR16("Distortion Place"),
        STR16("Pitch Place"),
        STR16("Filter Place"),
        STR16("Chorus Place"),
        STR16("Tremolo Place"),
        STR16("Diffuse Place"),
        STR16("Reverb Place"),
        STR16("Preset Place"),
        STR16("Delay Place"),
    };
    for (std::size_t i{}; i < EFFECT_STEP_COUNT; ++i)
    {
        auto  parameter = Parameter::QualityPlace + i;
        auto &range     = PARAMETER_RANGES[parameter];
        auto *place     = new EffectParameter{
            PLACE_TITLES[i], (Vst::ParamID)parameter, nullptr, range.minimum, range.maximum, range.initial, (int32)(range.maximum - range.minimum)
        };
        place->setPrecision(0);
        parameters.addParameter(place);
    }

    m_status = new StatusParameter{};
    parameters.addParameter(m_status);

    return kResultOk;
}

tresult PLUGIN_API Controller::setComponentState(IBStream *stream)
{
    auto state = read_state(stream);
    if (!state)
    {
        return kResultFalse;
    }

    auto message = select_saved_preset(state.value(), *m_catalog);
    m_edits      = clean_edits(*m_catalog, std::move(state->edits));
    m_history.clear();
    set_comparing(false);
    mark_preset_menu();

    for (std::size_t i{}; i < PARAMETER_COUNT; ++i)
    {
        setParamNormalized((Vst::ParamID)i, state->values[i]);
    }

    m_preset_message = std::move(message);
    update_status();

    return kResultOk;
}

Controller::Controller()  = default;
Controller::~Controller() = default;

IPlugView *PLUGIN_API Controller::createView(FIDString name)
{
    if (std::string_view{name} != Vst::ViewType::kEditor)
    {
        return nullptr;
    }

    auto *editor = new Editor{this, "Editor", "editor.uidesc"};
    editor->setZoomFactor(load_editor_size() / 100.0);
    m_display_mode = load_display_mode();
    m_theme        = &load_theme();
    set_layout_colors(editor, *m_theme);

    return editor;
}

tresult PLUGIN_API Controller::setParamNormalized(Vst::ParamID parameter, Vst::ParamValue value)
{
    if (!std::isfinite(value))
    {
        return kInvalidArgument;
    }

    auto old_value = getParamNormalized(parameter);
    auto result    = EditController::setParamNormalized(parameter, value);
    if (parameter == Parameter::PresetIndex && getParamNormalized(parameter) != old_value)
    {
        m_preset_message.clear();
        update_status();
        stop_asking_to_reset();
        set_comparing(false);
    }

    if ((parameter == Parameter::VoiceOn || parameter == Parameter::VoiceCodecType) && getParamNormalized(parameter) != old_value)
    {
        report_voice();
        update_status();
    }

    update_views();

    return result;
}

tresult Controller::receiveText(const char8 *text)
{
    m_processor_message = text;
    update_status();

    return kResultOk;
}

tresult PLUGIN_API Controller::notify(Vst::IMessage *message)
{
    if (m_display_receiver.onMessage(message))
    {
        return kResultTrue;
    }

    // The processor only answers when the values would crash the engine.
    if (auto change = read_preset_message(message))
    {
        store_edit(m_edits, (*m_catalog)[change->slot], change->values);
        mark_preset_menu();
        m_preset_message = "The engine can't play that, so it was changed back. Removing an effect could help.";
        update_status();
        update_views();

        return kResultOk;
    }

    double milliseconds{};
    if (message == nullptr
        || std::string_view{message->getMessageID()} != LOADED_MESSAGE
        || message->getAttributes()->getFloat(MILLISECONDS_ATTRIBUTE, milliseconds) != kResultTrue)
    {
        return EditController::notify(message);
    }

    m_load_message = std::format("Loaded in {:.0f} ms.", milliseconds);
    show_load_time();

    return kResultOk;
}

void PLUGIN_API Controller::queueOpened(Vst::DataExchangeUserContextID, uint32, TBool &is_on_background_thread)
{
    // The view can only be used on the editor's thread.
    is_on_background_thread = false;
}

void PLUGIN_API Controller::onDataExchangeBlocksReceived(Vst::DataExchangeUserContextID, uint32 block_count, Vst::DataExchangeBlock *blocks, TBool)
{
    if (m_display_view == nullptr)
    {
        return;
    }

    for (auto &&block : std::span{blocks, block_count})
    {
        if (block.size >= sizeof(DisplayBlock))
        {
            auto &display_block = *(DisplayBlock *)block.data;
            m_display_view->push(display_block.frames, display_block.sample_rate);
        }
    }
}

void Controller::update_status()
{
    // Long messages get cut off, so the tooltip has all of it.
    auto show = [&](const std::string &message)
    {
        m_status->set_message(message.c_str());
        if (m_status_label != nullptr)
        {
            m_status_label->setTooltipText(message.empty() ? nullptr : message.c_str());
        }
    };

    if (getParamNormalized(Parameter::VoiceOn) >= 0.5 && !has_voice_codec())
    {
        show(m_voice_codecs->error(voice_codec()));

        return;
    }

    // The load time goes away by itself, so the processor's message can wait for it.
    show(!m_preset_message.empty() ? m_preset_message : !m_load_message.empty() ? m_load_message : m_processor_message);
}

void Controller::show_load_time()
{
    if (m_editor == nullptr || m_load_message.empty())
    {
        return;
    }

    update_status();
    m_load_timer = VSTGUI::makeOwned<VSTGUI::CVSTGUITimer>(
        [this](VSTGUI::CVSTGUITimer *timer)
        {
            timer->stop();
            m_load_message.clear();
            update_status();
        },
        LOAD_TIME_MILLISECONDS
    );
}

VSTGUI::CView *
Controller::createCustomView(VSTGUI::UTF8StringPtr name, const VSTGUI::UIAttributes &, const VSTGUI::IUIDescription *, VSTGUI::VST3Editor *)
{
    if (std::string_view{name} == "DisplayView")
    {
        m_display_view = new DisplayView{*m_theme};
        m_display_view->set_mode(m_display_mode);

        return m_display_view;
    }

    if (std::string_view{name} == "EffectsList")
    {
        m_effects_list = new DragList{
            *m_theme,
            [this](const DragList::Order &rows)
            {
                // The rows are in the order of `EffectStep`.
                EffectOrder order{};
                std::ranges::transform(rows, order.begin(), [](std::size_t row) noexcept { return (EffectStep)row; });
                edit_order(order);
            }
        };

        return m_effects_list;
    }

    if (std::string_view{name} == "PresetList")
    {
        m_preset_list = new PresetList{
            *m_theme,
            [this](const PresetChange &change) { edit_preset(change); },
            [this](bool is_starting) { is_starting ? begin_step() : end_step(); }
        };

        return m_preset_list;
    }

    if (std::string_view{name} == "GamesPage")
    {
        m_games_page = new GamesPage{
            *m_theme,
            [this](std::uint32_t hidden_games)
            {
                save_setting(HIDDEN_GAMES_NAME, hidden_games);
                fill_preset_menu();
                update_views();
            }
        };
        if (m_is_games_page_open)
        {
            m_games_page->refresh(load_setting(HIDDEN_GAMES_NAME));
        }

        return m_games_page;
    }

    return std::string_view{name} == "SmoothScrollView" ? new SmoothScrollView{*m_theme} : create_steam_control(name, *m_theme);
}

VSTGUI::CView *
Controller::verifyView(VSTGUI::CView *view, const VSTGUI::UIAttributes &attributes, const VSTGUI::IUIDescription *, VSTGUI::VST3Editor *)
{
    if (attributes.hasAttribute("status-label"))
    {
        m_status_label = view;
        update_status();
    }

    auto *menu = dynamic_cast<VSTGUI::COptionMenu *>(view);
    if (menu != nullptr)
    {
        if (attributes.hasAttribute("preset-menu"))
        {
            m_preset_menu = menu;
            menu->setStyle(menu->getStyle() | VSTGUI::COptionMenu::kCheckStyle);
            menu->setDefaultValue(0.0f);
            menu->setAttribute(RESET_ATTRIBUTE, true);
            menu->registerControlListener(this);
            menu->registerOptionMenuListener(this);
            fill_preset_menu();
            update_views();
        }

        if (attributes.hasAttribute("theme-menu"))
        {
            for (auto &&theme : themes())
            {
                menu->addEntry(new VSTGUI::CMenuItem{theme.name, (std::int32_t)theme.id});
            }

            menu->setStyle(menu->getStyle() | VSTGUI::COptionMenu::kCheckStyle);
            menu->setValue((float)(m_theme - themes().data()));
            menu->registerControlListener(this);
            m_theme_menu = menu;
        }

        if (attributes.hasAttribute("size-menu"))
        {
            for (auto &&size : EDITOR_SIZES)
            {
                menu->addEntry(new VSTGUI::CMenuItem{std::format("{}%", size), (std::int32_t)size});
            }

            menu->setStyle(menu->getStyle() | VSTGUI::COptionMenu::kCheckStyle);
            menu->setValue((float)(std::ranges::find(EDITOR_SIZES, load_editor_size()) - EDITOR_SIZES.begin()));
            menu->registerControlListener(this);
            m_size_menu = menu;
        }

        if (attributes.hasAttribute("display-menu"))
        {
            for (auto &&choice : DISPLAY_CHOICES)
            {
                menu->addEntry(new VSTGUI::CMenuItem{choice.name, (std::int32_t)choice.mode});
            }

            menu->setStyle(menu->getStyle() | VSTGUI::COptionMenu::kCheckStyle);
            menu->setValue((float)(std::ranges::find(DISPLAY_CHOICES, m_display_mode, &DisplayChoice::mode) - DISPLAY_CHOICES.begin()));
            menu->registerControlListener(this);
            m_display_menu = menu;
        }

        if (attributes.hasAttribute("note-menu"))
        {
            for (auto &&note : NOTES)
            {
                auto *item = new VSTGUI::CCommandMenuItem{VSTGUI::CCommandMenuItem::Desc{note.name}};
                item->setActions([this, ticks = note.ticks](VSTGUI::CCommandMenuItem *) { edit(Parameter::DelaySteps, ticks); });
                menu->addEntry(item);
            }
        }
    }

    if (view == m_effects_list)
    {
        m_effects_list->find_rows();
        update_views();
    }

    if (view == m_preset_list)
    {
        update_views();
    }

    if (attributes.hasAttribute("preset-name"))
    {
        m_preset_name = dynamic_cast<VSTGUI::CTextLabel *>(view);
        update_views();
    }

    if (attributes.hasAttribute("delay-name"))
    {
        m_delay_name = dynamic_cast<VSTGUI::CTextLabel *>(view);
        update_views();
    }

    auto *control = dynamic_cast<VSTGUI::CControl *>(view);
    auto *action  = attributes.getAttributeValue("action");
    if (control != nullptr && action != nullptr)
    {
        // VSTGUI resets a control on Ctrl+click and hides the click from it. These buttons have no parameter, so there's nothing to reset.
        VSTGUI::CControl::CheckDefaultValueEventFunc = [](VSTGUI::CControl *control, VSTGUI::MouseDownEvent &event)
        {
            std::uint32_t size{};
            auto         *steam_control = dynamic_cast<SteamControl *>(control);
            bool          is_locked     = steam_control != nullptr && !steam_control->is_enabled();
            bool          can_reset     = !is_locked && (control->getTag() != -1 || control->getAttributeSize(RESET_ATTRIBUTE, size));

            return can_reset && event.buttonState.isLeft() && event.modifiers.is(VSTGUI::ModifierKey::Control);
        };

        control->registerControlListener(this);
        m_action_buttons.emplace_back(control, *action);
        update_views();

        auto *button = dynamic_cast<VSTGUI::CTextButton *>(view);
        if (*action == "open-repository")
        {
            button->setTitle(std::format("Created by angelfor3v3r (Dexxi) | {} ({})", VERSION_NAME, COMMIT_HASH).c_str());
            button->setTooltipText(std::format("Left click to open {} in your browser", REPOSITORY_URL).c_str());
        }
        else if (*action == "open-kofi")
        {
            button->setTooltipText(std::format("Left click to open {} in your browser", KOFI_URL).c_str());
        }
        else if (*action == "reset-preset")
        {
            button->setTitle(RESET_TITLE);
            m_reset_button = button;
        }
    }

    auto *switch_name = attributes.getAttributeValue("enabled-by");
    if (switch_name != nullptr)
    {
        auto found = std::ranges::find(SWITCHES, *switch_name, &Switch::name);
        if (found != SWITCHES.end())
        {
            m_dimmed_views.emplace_back(view, &*found);
            update_views();
        }
    }

    auto *condition = attributes.getAttributeValue("visible-when");
    if (condition != nullptr)
    {
        m_conditional_views.emplace_back(view, *condition);
        update_views();
    }

    return view;
}

void Controller::didOpen(VSTGUI::VST3Editor *editor)
{
    m_editor = editor;
    editor->getFrame()->registerKeyboardHook(this);

    // The layout has the display in it, so this is the size with it.
    VSTGUI::CPoint smallest{};
    editor->getEditorSizeConstrains(smallest, m_full_size);
    start_views();
    show_load_time();
}

void Controller::start_views()
{
    auto  convert = [](const VSTGUI::CColor &color) noexcept { return RGB(color.red, color.green, color.blue); };
    auto *window  = (HWND)m_editor->getFrame()->getPlatformFrame()->getPlatformRepresentation();
    m_menu_theme  = std::make_unique<MenuTheme>(
        window,
        MenuColors{
            .background         = convert(m_theme->menu_background),
            .text               = convert(m_theme->menu_text),
            .selection          = convert(m_theme->menu_selection),
            .selected_text      = convert(m_theme->menu_selected_text),
            .heading_background = convert(m_theme->menu_heading_background),
            .heading_text       = convert(m_theme->menu_heading_text),
            .tooltip_background = convert(m_theme->tooltip_background),
            .tooltip_text       = convert(m_theme->tooltip_text),
        }
    );
    m_menu_theme->set_zoom(m_editor->getZoomFactor());

    apply_display_mode();
}

void Controller::rebuild_editor()
{
    // An open text box still belongs to the old views.
    m_editor->getFrame()->setFocusView(nullptr);
    m_history.finish();
    forget_views();

    // VSTGUI makes the new views for the whole window, so it has to be that big first.
    m_editor->setEditorSizeConstrains(m_full_size, m_full_size);
    set_layout_colors(m_editor, *m_theme);
    ((Editor *)m_editor)->requestRecreateView();
    start_views();
}

void Controller::willClose(VSTGUI::VST3Editor *editor)
{
    editor->getFrame()->unregisterKeyboardHook(this);
    m_history.finish();
    set_comparing(false);
    send_switch(DISPLAY_MESSAGE, false);

    if (m_load_timer != nullptr)
    {
        m_load_timer = nullptr;
        m_load_message.clear();
        update_status();
    }

    m_theme_timer = nullptr;
    forget_views();
    m_editor = nullptr;
}

void Controller::forget_views()
{
    stop_asking_to_reset();

    if (m_preset_menu != nullptr)
    {
        // An open menu outlives the editor for a moment, and still tells its listeners when it closes.
        m_preset_menu->unregisterOptionMenuListener(this);
    }

    m_reset_timer  = nullptr;
    m_reset_button = nullptr;
    m_menu_theme   = nullptr;
    m_preset_menu  = nullptr;
    m_theme_menu   = nullptr;
    m_size_menu    = nullptr;
    m_display_menu = nullptr;
    m_display_view = nullptr;
    m_effects_list = nullptr;
    m_preset_list  = nullptr;
    m_games_page   = nullptr;
    m_preset_name  = nullptr;
    m_delay_name   = nullptr;
    m_status_label = nullptr;
    m_dimmed_views.clear();
    m_conditional_views.clear();
    m_action_buttons.clear();
}

void Controller::edit_order(const EffectOrder &order)
{
    // In a group, so hosts can undo it in one step.
    startGroupEdit();
    for (std::size_t i{}; i < order.size(); ++i)
    {
        auto parameter = (Vst::ParamID)(Parameter::QualityPlace + (std::size_t)order[i]);
        auto place     = (double)(i + 1);
        if (std::lround(to_plain(parameter, getParamNormalized(parameter))) != std::lround(place))
        {
            edit(parameter, place);
        }
    }

    finishGroupEdit();
}

void Controller::edit(Vst::ParamID parameter, double value)
{
    edit_normalized(parameter, to_normalized(parameter, value));
}

void Controller::edit_normalized(Vst::ParamID parameter, double value)
{
    beginEdit(parameter);
    setParamNormalized(parameter, value);
    performEdit(parameter, value);
    endEdit(parameter);
}

tresult Controller::beginEdit(Vst::ParamID parameter)
{
    begin_step();
    m_history.note(parameter, getParamNormalized(parameter));

    return EditController::beginEdit(parameter);
}

tresult Controller::performEdit(Vst::ParamID parameter, Vst::ParamValue value)
{
    m_history.note(parameter, value);

    return EditController::performEdit(parameter, value);
}

tresult Controller::endEdit(Vst::ParamID parameter)
{
    auto result = EditController::endEdit(parameter);
    end_step();

    return result;
}

tresult Controller::startGroupEdit()
{
    begin_step();

    return EditController::startGroupEdit();
}

tresult Controller::finishGroupEdit()
{
    auto result = EditController::finishGroupEdit();
    end_step();

    return result;
}

void Controller::begin_step() noexcept
{
    if (!m_is_applying_step)
    {
        m_history.begin();
    }
}

void Controller::end_step()
{
    if (!m_is_applying_step && m_history.end())
    {
        update_views();
    }
}

void Controller::undo()
{
    if (auto *step = m_history.undo())
    {
        apply_step(*step, &HistoryStep::Parameter::before, &HistoryStep::Preset::before);
    }
}

void Controller::redo()
{
    if (auto *step = m_history.redo())
    {
        apply_step(*step, &HistoryStep::Parameter::after, &HistoryStep::Preset::after);
    }
}

void Controller::apply_step(const HistoryStep &step, double HistoryStep::Parameter::*value, PresetValues HistoryStep::Preset::*values)
{
    m_is_applying_step = true;
    startGroupEdit();
    for (auto &&parameter : step.parameters)
    {
        edit_normalized(parameter.id, parameter.*value);
    }

    finishGroupEdit();

    for (auto &&preset : step.presets)
    {
        edit_preset({.slot = preset.slot, .values = preset.*values});
    }

    m_is_applying_step = false;
    update_views();
}

void Controller::onKeyboardEvent(VSTGUI::KeyboardEvent &event, VSTGUI::CFrame *frame)
{
    // An open text box has its own undo.
    bool is_control = event.modifiers.has(VSTGUI::ModifierKey::Control) && !event.modifiers.has(VSTGUI::ModifierKey::Alt);
    if (event.type != VSTGUI::EventType::KeyDown || !is_control || dynamic_cast<VSTGUI::CTextEdit *>(frame->getFocusView()) != nullptr)
    {
        return;
    }

    bool is_shifted = event.modifiers.has(VSTGUI::ModifierKey::Shift);
    bool is_redo    = event.character == 'y' || (event.character == 'z' && is_shifted);
    if (!is_redo && event.character != 'z')
    {
        return;
    }

    // With nothing to undo here, the host can have it.
    event.consumed = is_redo ? m_history.can_redo() : m_history.can_undo();
    is_redo ? redo() : undo();
}

void Controller::fill_preset_menu()
{
    auto                    &catalog      = *m_catalog;
    auto                     hidden_games = load_setting(HIDDEN_GAMES_NAME);
    std::vector<std::size_t> order{};
    for (std::size_t i{}; i < PRESET_SLOT_COUNT; ++i)
    {
        bool is_hidden = i != 0 && (hidden_games >> (DWORD)catalog[i].identity.game & 1) != 0;
        if (catalog[i].is_listed && !is_hidden)
        {
            order.emplace_back(i);
        }
    }

    // Slot 0 is `None`, which stays on top.
    std::ranges::sort(
        order,
        {},
        [&](std::size_t i) { return std::tuple{i != 0, Catalog::menu_order(catalog[i].identity.game), catalog[i].identity.name, catalog[i].number}; }
    );

    m_user_presets = read_user_presets(user_presets_directory(), catalog);
    std::erase_if(m_user_presets, [&](auto &&preset) { return std::ranges::find(order, preset.slot) == order.end(); });
    std::ranges::sort(
        m_user_presets,
        {},
        [&](auto &&preset) { return std::tuple{preset.path.parent_path(), Catalog::menu_order(catalog[preset.slot].identity.game), preset.name}; }
    );

    auto add_heading = [&](std::string_view title)
    {
        auto *heading = new VSTGUI::CMenuItem{std::string{title}, -1};
        heading->setIsTitle();
        m_preset_menu->addEntry(heading);
    };

    m_preset_menu->removeAllEntry();
    for (std::size_t i{}; i < order.size(); ++i)
    {
        auto game = catalog[order[i]].identity.game;
        if (i == 1 || (i > 1 && game != catalog[order[i - 1]].identity.game))
        {
            add_heading(PRESET_GAME_NAMES[(std::size_t)game]);
        }

        m_preset_menu->addEntry(new VSTGUI::CMenuItem{catalog.title(order[i]), (std::int32_t)order[i]});
    }

    if (!m_user_presets.empty())
    {
        add_heading("User");
    }

    std::map<std::filesystem::path, VSTGUI::COptionMenu *> folders{{std::filesystem::path{}, m_preset_menu}};
    auto find_folder = [&](this auto &&self, const std::filesystem::path &path) -> VSTGUI::COptionMenu *
    {
        auto [folder, is_new] = folders.try_emplace(path);
        if (is_new)
        {
            auto  submenu = VSTGUI::makeOwned<VSTGUI::COptionMenu>(VSTGUI::CRect{}, nullptr, -1, nullptr, nullptr, VSTGUI::COptionMenu::kCheckStyle);
            auto *item    = new VSTGUI::CMenuItem{convert_text<std::string>(path.filename().native()), -1};
            item->setSubmenu(submenu);
            self(path.parent_path())->addEntry(item);
            folder->second = submenu;
        }

        return folder->second;
    };

    m_preset_entries = std::move(order);
    for (std::size_t i{}; i < m_user_presets.size(); ++i)
    {
        auto entry = PRESET_SLOT_COUNT + i;
        find_folder(m_user_presets[i].path.parent_path())->addEntry(new VSTGUI::CMenuItem{user_label(m_user_presets[i]), (std::int32_t)entry});
        m_preset_entries.emplace_back(entry);
    }

    mark_preset_menu();
}

void Controller::onOptionMenuPrePopup(VSTGUI::COptionMenu *)
{
    fill_preset_menu();
    update_views();
}

bool Controller::onOptionMenuSetPopupResult(VSTGUI::COptionMenu *, VSTGUI::COptionMenu *selected_menu, std::int32_t index)
{
    pick_preset((std::size_t)selected_menu->getEntry(index)->getTag());

    return true;
}

std::string Controller::user_label(const UserPreset &preset) const noexcept
{
    return std::format("{}: {}", PRESET_GAME_LABELS[(std::size_t)(*m_catalog)[preset.slot].identity.game], preset.name);
}

UserPreset *Controller::find_user_preset(std::size_t slot)
{
    auto *values = find_edit(m_edits, (*m_catalog)[slot]);
    if (values == nullptr)
    {
        return nullptr;
    }

    // Two files can have the same values, and then it's the one that was picked last.
    UserPreset *found{};
    for (auto &&preset : m_user_presets)
    {
        if (preset.slot == slot && preset.values == *values && (found == nullptr || preset.path == m_user_preset_path))
        {
            found = &preset;
        }
    }

    return found;
}

void Controller::pick_preset(std::size_t entry)
{
    // One undo takes back both the preset and its values.
    begin_step();
    auto slot = entry;
    if (entry >= PRESET_SLOT_COUNT)
    {
        auto &preset       = m_user_presets[entry - PRESET_SLOT_COUNT];
        slot               = preset.slot;
        m_user_preset_path = preset.path;
        edit_preset({.slot = slot, .values = preset.values});
    }
    else if (auto *user = find_user_preset(slot); user != nullptr)
    {
        // If the changes are still safe in a file, this can be the game's own preset again. The file could be gone since the menu was filled.
        auto presets = read_user_presets(user_presets_directory(), *m_catalog);
        if (std::ranges::any_of(presets, [&](auto &&preset) { return preset.slot == slot && preset.values == user->values; }))
        {
            edit_preset({.slot = slot, .values = (*m_catalog)[slot].effects.values});
        }
    }

    edit(Parameter::PresetIndex, (double)slot);
    end_step();
}

void Controller::save_preset()
{
    auto  slot   = preset_slot();
    auto &preset = (*m_catalog)[slot];
    auto *values = find_edit(m_edits, preset);
    if (m_editor == nullptr || values == nullptr)
    {
        return;
    }

    // Saving a preset again suggests its own file.
    SavedPreset     saved{.identity = preset.identity, .values = *values};
    bool            is_known = std::ranges::any_of(m_user_presets, [&](auto &&user) { return user.slot == slot && user.path == m_user_preset_path; });
    auto            directory = user_presets_directory();
    std::error_code error{};
    std::filesystem::create_directories(directory, error);

    auto folder = is_known ? directory / m_user_preset_path.parent_path() : directory;
    auto name   = is_known ? convert_text<std::string>(m_user_preset_path.stem().native()) : m_catalog->title(slot);

    // The host keeps running while the dialog is open, so it could even close the plugin.
    IPtr<Controller> self{this};
    auto            *window = m_editor->getFrame()->getPlatformFrame()->getPlatformRepresentation();
    auto             path   = ask_for_preset_path(window, folder, name);
    if (path.empty())
    {
        return;
    }

    auto result = save_user_preset(path, saved);
    m_preset_message.clear();
    if (result)
    {
        m_user_preset_path = path.lexically_relative(directory);
    }
    else
    {
        m_preset_message = std::move(result.error());
    }

    // The host removed the plugin, so there's nothing left to show this in.
    if (getParameterCount() == 0)
    {
        return;
    }

    if (m_preset_menu != nullptr)
    {
        fill_preset_menu();
    }

    update_status();
    update_views();
}

std::size_t Controller::preset_entry()
{
    auto  slot = preset_slot();
    auto *user = find_user_preset(slot);

    return user != nullptr ? PRESET_SLOT_COUNT + (std::size_t)(user - m_user_presets.data()) : slot;
}

void Controller::step_preset(std::int32_t direction)
{
    // Someone could've added or deleted files since the menu was filled.
    fill_preset_menu();

    // A project's preset might not be in the menu, for example when its game isn't installed, and then this starts at `None`.
    auto count    = (std::int32_t)m_preset_entries.size();
    auto found    = std::ranges::find(m_preset_entries, preset_entry());
    auto position = found == m_preset_entries.end() ? 0 : (std::int32_t)(found - m_preset_entries.begin());
    pick_preset(m_preset_entries[(std::size_t)((position + direction + count) % count)]);
}

std::string Controller::mark_preset(std::size_t slot, std::string text)
{
    if (find_edit(m_edits, (*m_catalog)[slot]) != nullptr && find_user_preset(slot) == nullptr)
    {
        text += " *";
    }

    return text;
}

void Controller::mark_preset_menu()
{
    if (m_preset_menu == nullptr)
    {
        return;
    }

    for (auto &&item : *m_preset_menu->getItems())
    {
        auto slot = (std::size_t)item->getTag();
        if (!item->isTitle() && slot < PRESET_SLOT_COUNT)
        {
            item->setTitle(mark_preset(slot, m_catalog->title(slot)).c_str());
        }
    }
}

void Controller::edit_preset(const PresetChange &change)
{
    set_comparing(false);

    auto &preset = (*m_catalog)[change.slot];
    auto *old    = find_edit(m_edits, preset);
    begin_step();
    m_history.note(change.slot, old != nullptr ? *old : preset.effects.values);
    m_history.note(change.slot, change.values);
    store_edit(m_edits, preset, change.values);
    mark_preset_menu();
    end_step();

    m_preset_message.clear();
    send_preset(change);
    update_status();
    update_views();

    // Hosts only notice changed parameters on their own.
    setDirty(true);
}

void Controller::click_reset()
{
    auto now = std::chrono::steady_clock::now();
    if (!m_is_asking_to_reset)
    {
        m_is_asking_to_reset = true;
        m_reset_click        = now;
        m_reset_button->setTitle(RESET_QUESTION);
        m_reset_button->invalid();
        m_reset_timer = VSTGUI::makeOwned<VSTGUI::CVSTGUITimer>([this](VSTGUI::CVSTGUITimer *) { stop_asking_to_reset(); }, RESET_MILLISECONDS);

        return;
    }

    // A double-click isn't an answer. Real ones are much faster than the longest time that Windows allows, and a quick yes should still count.
    if (now - m_reset_click < std::chrono::milliseconds{GetDoubleClickTime()} / 2)
    {
        return;
    }

    stop_asking_to_reset();
    auto slot = preset_slot();
    edit_preset({.slot = slot, .values = (*m_catalog)[slot].effects.values});
}

std::size_t Controller::preset_slot()
{
    return (std::size_t)std::lround(to_plain(Parameter::PresetIndex, getParamNormalized(Parameter::PresetIndex)));
}

void Controller::stop_asking_to_reset()
{
    if (!m_is_asking_to_reset)
    {
        return;
    }

    m_is_asking_to_reset = false;
    m_reset_timer->stop();
    m_reset_button->setTitle(RESET_TITLE);
    m_reset_button->invalid();
}

void Controller::set_comparing(bool is_comparing)
{
    if (is_comparing != m_is_comparing)
    {
        m_is_comparing = is_comparing;
        send_switch(COMPARE_MESSAGE, is_comparing);
        update_views();
    }
}

void Controller::open_games_page(bool is_open)
{
    // An open text box would stay on top of the page.
    m_editor->getFrame()->setFocusView(nullptr);
    stop_asking_to_reset();
    set_comparing(false);
    m_is_games_page_open = is_open;
    if (is_open)
    {
        m_games_page->refresh(load_setting(HIDDEN_GAMES_NAME));
    }

    update_views();
}

void Controller::send_preset(const PresetChange &change)
{
    auto message = owned(allocateMessage());
    if (message != nullptr)
    {
        write_preset_message(message, change);
        sendMessage(message);
    }
}

void Controller::valueChanged(VSTGUI::CControl *control)
{
    auto found = std::ranges::find(m_action_buttons, control, &ActionButton::button);
    if (found != m_action_buttons.end())
    {
        if (found->action == "compare-preset")
        {
            set_comparing(control->getValue() >= 0.5f);

            return;
        }

        // A button also reports when it goes back up.
        if (control->getValue() != control->getMax())
        {
            return;
        }

        if (found->action == "open-repository" || found->action == "open-kofi")
        {
            auto address = convert_text<std::wstring>(found->action == "open-kofi" ? KOFI_URL : REPOSITORY_URL);
            ShellExecute(nullptr, L"open", address.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        else if (found->action == "effects-tab" || found->action == "preset-tab")
        {
            m_is_preset_tab_open = found->action == "preset-tab";
            stop_asking_to_reset();
            set_comparing(false);
            update_views();
        }
        else if (found->action == "open-games" || found->action == "close-games")
        {
            open_games_page(found->action == "open-games");
        }
        else if (found->action == "refresh-games")
        {
            m_games_page->refresh(load_setting(HIDDEN_GAMES_NAME));
        }
        else if (found->action == "reset-preset")
        {
            click_reset();
        }
        else if (found->action == "save-preset")
        {
            // The dialog stays open for a while, so the button has to be done first.
            m_save_timer = VSTGUI::makeOwned<VSTGUI::CVSTGUITimer>(
                [this](VSTGUI::CVSTGUITimer *timer)
                {
                    timer->stop();
                    save_preset();
                },
                1
            );
        }
        else if (found->action == "undo")
        {
            undo();
        }
        else if (found->action == "redo")
        {
            redo();
        }
        else
        {
            step_preset(found->action == "next-preset" ? 1 : -1);
        }

        return;
    }

    if (control == m_theme_menu)
    {
        auto *theme = &themes()[(std::size_t)m_theme_menu->getValue()];
        if (theme != m_theme)
        {
            m_theme = theme;
            save_setting(THEME_NAME, (DWORD)theme->id);

            // The menu is one of the views that get replaced, and it's still in use here.
            m_theme_timer = VSTGUI::makeOwned<VSTGUI::CVSTGUITimer>(
                [this](VSTGUI::CVSTGUITimer *timer)
                {
                    timer->stop();
                    rebuild_editor();
                },
                1
            );
        }

        return;
    }

    if (control == m_size_menu)
    {
        auto size = (DWORD)m_size_menu->getCurrent()->getTag();
        save_setting(EDITOR_SIZE_NAME, size);
        m_editor->setZoomFactor(size / 100.0);
        m_menu_theme->set_zoom(size / 100.0);

        return;
    }

    if (control == m_display_menu)
    {
        m_display_mode = (DisplayMode)m_display_menu->getCurrent()->getTag();
        save_setting(DISPLAY_MODE_NAME, (DWORD)m_display_mode);
        apply_display_mode();

        return;
    }

    auto *item = m_preset_menu->getEntry((std::int32_t)m_preset_menu->getValue());
    if (item != nullptr && !item->isSeparator() && !item->isTitle())
    {
        pick_preset((std::size_t)item->getTag());
    }
}

void Controller::update_views()
{
    auto  slot = preset_slot();
    auto *user = find_user_preset(slot);

    if (m_preset_menu != nullptr)
    {
        // Moves the check mark.
        auto check = [tag = (std::int32_t)preset_entry()](this auto &&self, VSTGUI::COptionMenu &menu) -> bool
        {
            for (std::int32_t i{}; i < menu.getNbEntries(); ++i)
            {
                auto *item    = menu.getEntry(i);
                auto *submenu = item->getSubmenu();
                if (submenu != nullptr ? self(*submenu) : item->getTag() == tag)
                {
                    menu.setValue((float)i);

                    return true;
                }
            }

            return false;
        };

        if (!check(*m_preset_menu))
        {
            m_preset_menu->setValue(0.0f);
        }

        auto label = user != nullptr ? user_label(*user) : mark_preset(slot, m_catalog->label(slot));
        m_preset_menu->setAttribute(DROP_DOWN_TEXT_ATTRIBUTE, (std::uint32_t)label.size() + 1, label.c_str());
        m_preset_menu->invalid();
    }

    if (m_effects_list != nullptr)
    {
        std::array<double, EFFECT_STEP_COUNT> places{};
        for (std::size_t i{}; i < places.size(); ++i)
        {
            places[i] = getParamNormalized((Vst::ParamID)(Parameter::QualityPlace + i));
        }

        DragList::Order rows{};
        for (auto &&step : effect_order(places))
        {
            rows.emplace_back((std::size_t)step);
        }

        m_effects_list->set_order(rows);
    }

    if (m_preset_name != nullptr)
    {
        m_preset_name->setText((user != nullptr ? user->name : mark_preset(slot, m_catalog->title(slot))).c_str());
    }

    auto &preset = (*m_catalog)[slot];
    auto *values = find_edit(m_edits, preset);
    if (m_preset_list != nullptr)
    {
        m_preset_list->show(slot, preset, values != nullptr && !m_is_comparing ? *values : preset.effects.values, m_is_comparing);
    }

    for (auto &&[button, action] : m_action_buttons)
    {
        if (action == "effects-tab" || action == "preset-tab")
        {
            set_enabled(button, (action == "preset-tab") != m_is_preset_tab_open);
        }
        else if (action == "undo" || action == "redo")
        {
            set_enabled(button, action == "undo" ? m_history.can_undo() : m_history.can_redo());
        }
        else if (action == "compare-preset")
        {
            button->setValue(m_is_comparing ? 1.0f : 0.0f);
            button->invalid();
        }
    }

    auto mode = (DelayMode)std::lround(to_plain(Parameter::DelayType, getParamNormalized(Parameter::DelayType)));
    if (m_delay_name != nullptr)
    {
        m_delay_name->setText(mode == DelayMode::Off ? "Off" : mode == DelayMode::Standard ? "Standard" : "Ping-Pong");
    }

    for (auto &&[view, found_switch] : m_dimmed_views)
    {
        set_enabled(view, is_on(*found_switch));
    }

    // Showing the list can change `m_edits`, so this looks again.
    bool is_edited = find_edit(m_edits, preset) != nullptr;
    bool is_synced = getParamNormalized(Parameter::DelaySync) >= 0.5;
    bool is_speex  = getParamNormalized(Parameter::VoiceCodecType) >= 0.5;
    for (auto &&[view, condition] : m_conditional_views)
    {
        view->setVisible(
            condition == "standard"        ? mode == DelayMode::Standard
            : condition == "ping-pong"     ? mode == DelayMode::PingPong
            : condition == "celt"          ? !is_speex
            : condition == "speex"         ? is_speex
            : condition == "display-on"    ? m_display_mode != DisplayMode::Off
            : condition == "display-off"   ? m_display_mode == DisplayMode::Off
            : condition == "main-page"     ? !m_is_games_page_open
            : condition == "games-page"    ? m_is_games_page_open
            : condition == "effects-tab"   ? !m_is_preset_tab_open
            : condition == "preset-tab"    ? m_is_preset_tab_open
            : condition == "preset-edited" ? m_is_preset_tab_open && is_edited
                                           : (condition == "steps") == is_synced
        );
    }
}

bool Controller::is_on(const Switch &found_switch)
{
    auto parameters = std::span{found_switch.parameters}.first(found_switch.parameter_count);
    auto is_nonzero = [&](Vst::ParamID parameter) { return std::lround(to_plain(parameter, getParamNormalized(parameter))) != 0; };

    return std::ranges::all_of(parameters, is_nonzero) && (!found_switch.needs_voice_codec || has_voice_codec());
}

VoiceCodec Controller::voice_codec()
{
    return (VoiceCodec)std::lround(to_plain(Parameter::VoiceCodecType, getParamNormalized(Parameter::VoiceCodecType)));
}

bool Controller::has_voice_codec()
{
    return m_voice_codecs->has(voice_codec());
}

void Controller::apply_display_mode()
{
    m_display_view->set_mode(m_display_mode);
    update_views();

    bool is_on = m_display_mode != DisplayMode::Off;
    send_switch(DISPLAY_MESSAGE, is_on);

    // This resizes the window too.
    VSTGUI::CPoint size{m_full_size.x, m_full_size.y - (is_on ? 0.0 : DISPLAY_OFF_HEIGHT)};
    m_editor->setEditorSizeConstrains(size, size);
}

void Controller::send_switch(const char *message_id, bool is_on)
{
    auto message = owned(allocateMessage());
    if (message != nullptr)
    {
        message->setMessageID(message_id);
        message->getAttributes()->setFloat(ON_ATTRIBUTE, is_on ? 1.0 : 0.0);
        sendMessage(message);
    }
}

void Controller::report_voice()
{
    auto message = owned(allocateMessage());
    if (message == nullptr)
    {
        return;
    }

    message->setMessageID(VOICE_MESSAGE);
    message->getAttributes()->setFloat(VOICE_ON_ATTRIBUTE, getParamNormalized(Parameter::VoiceOn));
    message->getAttributes()->setFloat(VOICE_CODEC_ATTRIBUTE, getParamNormalized(Parameter::VoiceCodecType));
    sendMessage(message);

    // The codecs need time to collect a packet, so the host has to move the track to make up for it.
    if (componentHandler != nullptr)
    {
        componentHandler->restartComponent(Vst::kLatencyChanged);
    }
}

} // namespace source_dsp
