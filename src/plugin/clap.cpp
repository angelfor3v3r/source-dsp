// Lets CLAP hosts use the plugin. The VST3 processor and controller do all the work, and this is the host that they see.

#include <clap/clap.h>

#include "controller.hpp"
#include "parameters.hpp"
#include "processor.hpp"
#include "utility.hpp"
#include "version.hpp"

#include <pluginterfaces/base/fplatform.h>
#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/funknownimpl.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/base/smartpointer.h>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/gui/iplugviewcontentscalesupport.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <pluginterfaces/vst/vsttypes.h>
#include <public.sdk/source/common/memorystream.h>
#include <public.sdk/source/vst/hosting/hostclasses.h>
#include <public.sdk/source/vst/hosting/parameterchanges.h>
#include <vstgui/lib/platform/platformfactory.h>
#include <vstgui/lib/platform/win32/win32factory.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace Steinberg;

// The SDK's `dllmain.cpp` has these. VST3 hosts call them, but CLAP hosts don't, so `clap_entry` does it.
extern "C" bool InitDll();
extern "C" bool ExitDll();

namespace source_dsp
{

namespace
{

constexpr auto FEATURES = std::to_array<const char *>(
    {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_MULTI_EFFECTS, CLAP_PLUGIN_FEATURE_REVERB, CLAP_PLUGIN_FEATURE_STEREO, nullptr}
);

// Saved projects refer to the ID. Never change it.
constexpr clap_plugin_descriptor_t DESCRIPTOR{
    .clap_version = CLAP_VERSION,
    .id           = "com.github.angelfor3v3r.source-dsp",
    .name         = "Source DSP",
    .vendor       = "angelfor3v3r",
    .url          = REPOSITORY_URL,
    .manual_url   = REPOSITORY_URL,
    .support_url  = REPOSITORY_URL,
    .version      = VERSION_NAME,
    .description  = "Fan-made plugin with the real sound effects from games on Valve's engines",
    .features     = FEATURES.data(),
};

using HostInterfaces = U::Directly<Vst::IComponentHandler, Vst::IComponentHandler2, IPlugFrame>;

class ClapPlugin final : public U::ImplementsNonDestroyable<HostInterfaces>
{
public:
    explicit ClapPlugin(const clap_host_t *host) noexcept : m_host{*host} {}

    ~ClapPlugin() override;

    ClapPlugin(const ClapPlugin &)             = delete;
    ClapPlugin &operator= (const ClapPlugin &) = delete;

    const clap_plugin_t *clap_plugin() const noexcept { return &m_plugin; }

    // The controller calls these when something changes in the editor.
    tresult PLUGIN_API beginEdit(Vst::ParamID parameter) override;
    tresult PLUGIN_API performEdit(Vst::ParamID parameter, Vst::ParamValue value) override;
    tresult PLUGIN_API endEdit(Vst::ParamID parameter) override;
    tresult PLUGIN_API restartComponent(int32 flags) override;
    tresult PLUGIN_API setDirty(TBool state) override;
    tresult PLUGIN_API requestOpenEditor(FIDString) override { return kNotImplemented; }
    tresult PLUGIN_API startGroupEdit() override { return kResultOk; }
    tresult PLUGIN_API finishGroupEdit() override { return kResultOk; }
    tresult PLUGIN_API resizeView(IPlugView *view, ViewRect *size) override;

private:
    // Something the user did in the editor, on its way to the processor and the host.
    struct Edit
    {
        Vst::ParamID parameter{};

        // One of CLAP's event types.
        std::uint16_t type{};

        double value{};
    };

    // The type can't be `auto`, because the callbacks below use this before the class is complete.
    static ClapPlugin &self(const clap_plugin_t *plugin) noexcept { return *(ClapPlugin *)plugin->plugin_data; }

    static const void *get_extension(const clap_plugin_t *, const char *id);

    // CLAP hosts get whole numbers for lists and switches. Everything else goes from 0 to 1, like in VST3.
    auto to_clap(Vst::ParamID parameter, double value) const noexcept
    {
        return m_steps[parameter] != 0 ? std::round(value * m_steps[parameter]) : value;
    }

    auto from_clap(Vst::ParamID parameter, double value) const noexcept { return m_steps[parameter] != 0 ? value / m_steps[parameter] : value; }

    bool init();
    bool activate(double sample_rate, std::uint32_t largest_block);
    void deactivate();
    void reset();
    void process(const clap_process_t &data);
    void flush(const clap_input_events_t *input, const clap_output_events_t *output);

    bool get_info(std::uint32_t index, clap_param_info_t &info) const;
    bool value_to_text(Vst::ParamID parameter, double value, std::span<char> text) const;
    bool text_to_value(Vst::ParamID parameter, const char *text, double &value) const;

    bool save(const clap_ostream_t &stream) const;
    bool load(const clap_istream_t &stream);

    bool open_editor();
    void close_editor();

    void add_edit(const Edit &edit);

    // Fills `m_changes` with what the host and the editor changed since the last block.
    void collect_changes(const clap_input_events_t *input, const clap_output_events_t *output);

    // Shows what the host changed. The controller can only be used on the main thread.
    void update_controller();

    static const clap_plugin_params_t      PARAMETERS;
    static const clap_plugin_state_t       STATE;
    static const clap_plugin_latency_t     LATENCY;
    static const clap_plugin_audio_ports_t AUDIO_PORTS;
    static const clap_plugin_gui_t         EDITOR;
    static const clap_plugin_render_t      RENDER;

    const clap_host_t         &m_host;
    const clap_host_params_t  *m_host_parameters{};
    const clap_host_state_t   *m_host_state{};
    const clap_host_latency_t *m_host_latency{};
    const clap_host_gui_t     *m_host_editor{};

    IPtr<Vst::HostApplication> m_application = owned(new Vst::HostApplication{});
    IPtr<Processor>            m_processor   = owned(new Processor{});
    IPtr<Controller>           m_controller  = Steinberg::owned(new Controller{});
    IPtr<IPlugView>            m_view{};

    std::array<std::int32_t, PARAMETER_COUNT> m_steps{};
    std::uint32_t                             m_latency{};
    bool                                      m_is_active{};

    // From the next `activate` on.
    bool m_is_offline{};

    bool m_is_ready{};

    // From the editor to the audio thread, which only tries to lock this. If it can't, it gets them in the next block.
    std::mutex            m_edits_mutex{};
    std::vector<Edit>     m_edits{};
    Vst::ParameterChanges m_changes{PARAMETER_COUNT};

    // From the audio thread to the editor.
    std::array<std::atomic<double>, PARAMETER_COUNT> m_values{};
    std::array<std::atomic<bool>, PARAMETER_COUNT>   m_has_changed{};

    clap_plugin_t m_plugin{
        .desc        = &DESCRIPTOR,
        .plugin_data = this,
        .init        = [](const clap_plugin_t *plugin) { return self(plugin).init(); },
        .destroy     = [](const clap_plugin_t *plugin) { std::unique_ptr<ClapPlugin>{&self(plugin)} = nullptr; },
        .activate    = [](const clap_plugin_t *plugin, double sample_rate, std::uint32_t, std::uint32_t largest_block)
        { return self(plugin).activate(sample_rate, largest_block); },
        .deactivate       = [](const clap_plugin_t *plugin) { self(plugin).deactivate(); },
        .start_processing = [](const clap_plugin_t *plugin) { return self(plugin).m_processor->setProcessing(true) == kResultOk; },
        .stop_processing  = [](const clap_plugin_t *plugin) { self(plugin).m_processor->setProcessing(false); },
        .reset            = [](const clap_plugin_t *plugin) { self(plugin).reset(); },
        .process          = [](const clap_plugin_t *plugin, const clap_process_t *data) -> clap_process_status
        {
            self(plugin).process(*data);

            // Some presets make their own sound, so this never sleeps.
            return CLAP_PROCESS_CONTINUE;
        },
        .get_extension  = get_extension,
        .on_main_thread = [](const clap_plugin_t *plugin) { self(plugin).update_controller(); },
    };
};

const clap_plugin_params_t ClapPlugin::PARAMETERS{
    .count    = [](const clap_plugin_t *) { return (std::uint32_t)PARAMETER_COUNT; },
    .get_info = [](const clap_plugin_t *plugin, std::uint32_t index, clap_param_info_t *info) { return self(plugin).get_info(index, *info); },
    .get_value =
        [](const clap_plugin_t *plugin, clap_id parameter, double *value)
    {
        if (parameter >= PARAMETER_COUNT)
        {
            return false;
        }

        auto &clap = self(plugin);
        clap.update_controller();
        *value = clap.to_clap(parameter, clap.m_controller->getParamNormalized(parameter));

        return true;
    },
    .value_to_text = [](const clap_plugin_t *plugin, clap_id parameter, double value, char *text, std::uint32_t size)
    { return self(plugin).value_to_text(parameter, value, {text, size}); },
    .text_to_value = [](const clap_plugin_t *plugin, clap_id parameter, const char *text, double *value)
    { return self(plugin).text_to_value(parameter, text, *value); },
    .flush = [](const clap_plugin_t *plugin, const clap_input_events_t *input, const clap_output_events_t *output)
    { self(plugin).flush(input, output); },
};

const clap_plugin_state_t ClapPlugin::STATE{
    .save = [](const clap_plugin_t *plugin, const clap_ostream_t *stream) { return self(plugin).save(*stream); },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) { return self(plugin).load(*stream); },
};

const clap_plugin_latency_t ClapPlugin::LATENCY{
    .get = [](const clap_plugin_t *plugin) { return self(plugin).m_processor->getLatencySamples(); },
};

const clap_plugin_render_t ClapPlugin::RENDER{
    .has_hard_realtime_requirement = [](const clap_plugin_t *) { return false; },
    .set =
        [](const clap_plugin_t *plugin, clap_plugin_render_mode mode)
    {
        self(plugin).m_is_offline = mode == CLAP_RENDER_OFFLINE;

        return true;
    },
};

const clap_plugin_audio_ports_t ClapPlugin::AUDIO_PORTS{
    .count = [](const clap_plugin_t *, bool) { return 1u; },
    .get =
        [](const clap_plugin_t *, std::uint32_t index, bool is_input, clap_audio_port_info_t *info)
    {
        if (index != 0)
        {
            return false;
        }

        *info = {.id = 0, .name = {}, .flags = CLAP_AUDIO_PORT_IS_MAIN, .channel_count = 2, .port_type = CLAP_PORT_STEREO, .in_place_pair = 0};
        std::ranges::copy(is_input ? std::string_view{"Input"} : std::string_view{"Output"}, info->name);

        return true;
    },
};

const clap_plugin_gui_t ClapPlugin::EDITOR{
    .is_api_supported = [](const clap_plugin_t *, const char *api, bool is_floating)
    { return std::string_view{api} == CLAP_WINDOW_API_WIN32 && !is_floating; },
    .get_preferred_api =
        [](const clap_plugin_t *, const char **api, bool *is_floating)
    {
        *api         = CLAP_WINDOW_API_WIN32;
        *is_floating = false;

        return true;
    },
    .create = [](const clap_plugin_t *plugin, const char *api, bool is_floating)
    { return std::string_view{api} == CLAP_WINDOW_API_WIN32 && !is_floating && self(plugin).open_editor(); },
    .destroy = [](const clap_plugin_t *plugin) { self(plugin).close_editor(); },
    .set_scale =
        [](const clap_plugin_t *plugin, double scale)
    {
        auto support = U::cast<IPlugViewContentScaleSupport>(self(plugin).m_view);

        return support && support->setContentScaleFactor((float)scale) == kResultTrue;
    },
    .get_size =
        [](const clap_plugin_t *plugin, std::uint32_t *width, std::uint32_t *height)
    {
        ViewRect size{};
        if (self(plugin).m_view->getSize(&size) != kResultTrue)
        {
            return false;
        }

        *width  = (std::uint32_t)size.getWidth();
        *height = (std::uint32_t)size.getHeight();

        return true;
    },
    // The size menu in the editor changes it instead.
    .can_resize       = [](const clap_plugin_t *) { return false; },
    .get_resize_hints = [](const clap_plugin_t *, clap_gui_resize_hints_t *) { return false; },
    .adjust_size      = [](const clap_plugin_t *, std::uint32_t *, std::uint32_t *) { return false; },
    .set_size =
        [](const clap_plugin_t *plugin, std::uint32_t width, std::uint32_t height)
    {
        ViewRect size{0, 0, (int32)width, (int32)height};

        return self(plugin).m_view->onSize(&size) == kResultTrue;
    },
    .set_parent = [](const clap_plugin_t *plugin, const clap_window_t *window)
    { return self(plugin).m_view->attached(window->win32, kPlatformTypeHWND) == kResultTrue; },
    .set_transient = [](const clap_plugin_t *, const clap_window_t *) { return false; },
    .suggest_title = [](const clap_plugin_t *, const char *) {},
    .show          = [](const clap_plugin_t *) { return true; },
    .hide          = [](const clap_plugin_t *) { return true; },
};

ClapPlugin::~ClapPlugin()
{
    close_editor();

    if (m_is_ready)
    {
        m_controller->setComponentHandler(nullptr);
        m_processor->disconnect(m_controller);
        m_controller->disconnect(m_processor);
        m_controller->terminate();
        m_processor->terminate();
    }
}

tresult PLUGIN_API ClapPlugin::beginEdit(Vst::ParamID parameter)
{
    add_edit({.parameter = parameter, .type = CLAP_EVENT_PARAM_GESTURE_BEGIN});

    return kResultOk;
}

tresult PLUGIN_API ClapPlugin::performEdit(Vst::ParamID parameter, Vst::ParamValue value)
{
    add_edit({.parameter = parameter, .type = CLAP_EVENT_PARAM_VALUE, .value = value});

    return kResultOk;
}

tresult PLUGIN_API ClapPlugin::endEdit(Vst::ParamID parameter)
{
    add_edit({.parameter = parameter, .type = CLAP_EVENT_PARAM_GESTURE_END});

    return kResultOk;
}

// Hosts only ask for the latency when they activate the plugin.
tresult PLUGIN_API ClapPlugin::restartComponent(int32 flags)
{
    if ((flags & Vst::kLatencyChanged) != 0 && m_is_active)
    {
        m_host.request_restart(&m_host);
    }

    return kResultOk;
}

tresult PLUGIN_API ClapPlugin::setDirty(TBool state)
{
    if (state != 0 && m_host_state != nullptr)
    {
        m_host_state->mark_dirty(&m_host);
    }

    return kResultOk;
}

tresult PLUGIN_API ClapPlugin::resizeView(IPlugView *view, ViewRect *size)
{
    if (m_host_editor == nullptr || !m_host_editor->request_resize(&m_host, (std::uint32_t)size->getWidth(), (std::uint32_t)size->getHeight()))
    {
        return kResultFalse;
    }

    return view->onSize(size);
}

const void *ClapPlugin::get_extension(const clap_plugin_t *, const char *id)
{
    std::string_view name = id;

    return name == CLAP_EXT_PARAMS      ? (const void *)&PARAMETERS
         : name == CLAP_EXT_STATE       ? (const void *)&STATE
         : name == CLAP_EXT_LATENCY     ? (const void *)&LATENCY
         : name == CLAP_EXT_AUDIO_PORTS ? (const void *)&AUDIO_PORTS
         : name == CLAP_EXT_GUI         ? (const void *)&EDITOR
         : name == CLAP_EXT_RENDER      ? (const void *)&RENDER
                                        : nullptr;
}

bool ClapPlugin::init()
{
    m_host_parameters = (const clap_host_params_t *)m_host.get_extension(&m_host, CLAP_EXT_PARAMS);
    m_host_state      = (const clap_host_state_t *)m_host.get_extension(&m_host, CLAP_EXT_STATE);
    m_host_latency    = (const clap_host_latency_t *)m_host.get_extension(&m_host, CLAP_EXT_LATENCY);
    m_host_editor     = (const clap_host_gui_t *)m_host.get_extension(&m_host, CLAP_EXT_GUI);

    if (m_processor->initialize(m_application) != kResultOk)
    {
        return false;
    }

    if (m_controller->initialize(m_application) != kResultOk)
    {
        m_processor->terminate();

        return false;
    }

    m_is_ready = true;
    m_controller->setComponentHandler(this);
    m_processor->connect(m_controller);
    m_controller->connect(m_processor);

    m_processor->activateBus(Vst::kAudio, Vst::kInput, 0, true);
    m_processor->activateBus(Vst::kAudio, Vst::kOutput, 0, true);

    for (std::size_t i{}; i < PARAMETER_COUNT; ++i)
    {
        m_steps[i] = m_controller->getParameterObject((Vst::ParamID)i)->getInfo().stepCount;
    }

    // The processor starts with a random seed, which the controller doesn't know yet.
    auto state = owned(new MemoryStream{});
    m_processor->getState(state);
    state->seek(0, IBStream::kIBSeekSet, nullptr);

    return m_controller->setComponentState(state) == kResultOk;
}

bool ClapPlugin::activate(double sample_rate, std::uint32_t largest_block)
{
    Vst::ProcessSetup setup{
        .processMode        = m_is_offline ? Vst::kOffline : Vst::kRealtime,
        .symbolicSampleSize = Vst::kSample32,
        .maxSamplesPerBlock = (int32)largest_block,
        .sampleRate         = sample_rate
    };
    if (m_processor->setupProcessing(setup) != kResultOk || m_processor->setActive(true) != kResultOk)
    {
        return false;
    }

    m_is_active = true;

    auto latency = m_processor->getLatencySamples();
    if (latency != m_latency && m_host_latency != nullptr)
    {
        m_host_latency->changed(&m_host);
    }

    m_latency = latency;

    return true;
}

void ClapPlugin::deactivate()
{
    m_processor->setActive(false);
    m_is_active = false;
}

// The processor cuts off its echoes and reverb when this turns off.
void ClapPlugin::reset()
{
    m_processor->setProcessing(false);
    m_processor->setProcessing(true);
}

void ClapPlugin::process(const clap_process_t &data)
{
    collect_changes(data.in_events, data.out_events);

    Vst::ProcessContext context{};
    if (data.transport != nullptr && (data.transport->flags & CLAP_TRANSPORT_HAS_TEMPO) != 0)
    {
        context.state = Vst::ProcessContext::kTempoValid;
        context.tempo = data.transport->tempo;
    }

    Vst::AudioBusBuffers input{};
    input.numChannels      = 2;
    input.channelBuffers32 = data.audio_inputs[0].data32;

    Vst::AudioBusBuffers output{};
    output.numChannels      = 2;
    output.channelBuffers32 = data.audio_outputs[0].data32;

    Vst::ProcessData process_data{};
    process_data.numSamples            = (int32)data.frames_count;
    process_data.numInputs             = 1;
    process_data.numOutputs            = 1;
    process_data.inputs                = &input;
    process_data.outputs               = &output;
    process_data.inputParameterChanges = &m_changes;
    process_data.processContext        = &context;
    m_processor->process(process_data);
}

void ClapPlugin::flush(const clap_input_events_t *input, const clap_output_events_t *output)
{
    collect_changes(input, output);

    // An empty block only changes parameters.
    Vst::ProcessData data{};
    data.inputParameterChanges = &m_changes;
    m_processor->process(data);
}

bool ClapPlugin::get_info(std::uint32_t index, clap_param_info_t &info) const
{
    if (index >= PARAMETER_COUNT)
    {
        return false;
    }

    auto &vst_info = m_controller->getParameterObject(index)->getInfo();
    info           = {
        .id            = index,
        .flags         = CLAP_PARAM_IS_AUTOMATABLE,
        .cookie        = nullptr,
        .name          = {},
        .module        = {},
        .min_value     = 0.0,
        .max_value     = (double)std::max(m_steps[index], 1),
        .default_value = to_clap(index, vst_info.defaultNormalizedValue),
    };
    info.flags |= m_steps[index] != 0 ? CLAP_PARAM_IS_STEPPED : 0;
    info.flags |= (vst_info.flags & Vst::ParameterInfo::kIsList) != 0 ? CLAP_PARAM_IS_ENUM : 0;
    info.flags |= (vst_info.flags & Vst::ParameterInfo::kIsBypass) != 0 ? CLAP_PARAM_IS_BYPASS : 0;
    copy_text(vst_info.title, info.name);

    return true;
}

bool ClapPlugin::value_to_text(Vst::ParamID parameter, double value, std::span<char> text) const
{
    Vst::String128 string{};
    if (parameter >= PARAMETER_COUNT || m_controller->getParamStringByValue(parameter, from_clap(parameter, value), string) != kResultTrue)
    {
        return false;
    }

    auto &units  = m_controller->getParameterObject(parameter)->getInfo().units;
    auto  result = convert_text<std::string>(string);
    if (units[0] != 0)
    {
        result += ' ';
        result += convert_text<std::string>(units);
    }

    copy_text(result, text);

    return true;
}

bool ClapPlugin::text_to_value(Vst::ParamID parameter, const char *text, double &value) const
{
    if (parameter >= PARAMETER_COUNT)
    {
        return false;
    }

    // The VST3 SDK can't read a switch's `On` and `Off`, so look for the step with this text.
    for (std::int32_t i{}; i <= m_steps[parameter] && m_steps[parameter] != 0; ++i)
    {
        std::array<char, 128> step_text{};
        if (value_to_text(parameter, i, step_text) && std::string_view{step_text.data()} == text)
        {
            value = i;

            return true;
        }
    }

    Vst::String128 string{};
    copy_text(text, string);
    if (m_controller->getParamValueByString(parameter, string, value) != kResultTrue)
    {
        return false;
    }

    value = to_clap(parameter, value);

    return true;
}

// These are the same bytes that the VST3 saves.
bool ClapPlugin::save(const clap_ostream_t &stream) const
{
    auto state = owned(new MemoryStream{});
    if (m_processor->getState(state) != kResultOk)
    {
        return false;
    }

    // Hosts can take less than they're given.
    for (TSize position{}; position < state->getSize();)
    {
        auto count = stream.write(&stream, state->getData() + position, (std::uint64_t)(state->getSize() - position));
        if (count <= 0)
        {
            return false;
        }

        position += count;
    }

    return true;
}

bool ClapPlugin::load(const clap_istream_t &stream)
{
    auto                   state = owned(new MemoryStream{});
    std::array<char, 4096> buffer{};
    std::int64_t           count{};
    while ((count = stream.read(&stream, buffer.data(), buffer.size())) > 0)
    {
        state->write(buffer.data(), (int32)count, nullptr);
    }

    state->seek(0, IBStream::kIBSeekSet, nullptr);
    if (count < 0 || m_processor->setState(state) != kResultOk)
    {
        return false;
    }

    // Older changes shouldn't end up in the project that was just opened.
    {
        std::scoped_lock lock{m_edits_mutex};
        m_edits.clear();
    }

    for (auto &&has_changed : m_has_changed)
    {
        has_changed.store(false);
    }

    state->seek(0, IBStream::kIBSeekSet, nullptr);
    m_controller->setComponentState(state);

    if (m_host_parameters != nullptr)
    {
        m_host_parameters->rescan(&m_host, CLAP_PARAM_RESCAN_VALUES);
    }

    return true;
}

bool ClapPlugin::open_editor()
{
    m_view = owned(m_controller->createView(Vst::ViewType::kEditor));
    if (m_view == nullptr)
    {
        return false;
    }

    m_view->setFrame(this);

    return true;
}

void ClapPlugin::close_editor()
{
    if (m_view != nullptr)
    {
        m_view->setFrame(nullptr);
        m_view->removed();
        m_view = nullptr;
    }
}

void ClapPlugin::add_edit(const Edit &edit)
{
    {
        std::scoped_lock lock{m_edits_mutex};
        m_edits.emplace_back(edit);
    }

    // Without any audio, the host has to come and get it.
    if (m_host_parameters != nullptr)
    {
        m_host_parameters->request_flush(&m_host);
    }
}

void ClapPlugin::collect_changes(const clap_input_events_t *input, const clap_output_events_t *output)
{
    m_changes.clearQueue();
    auto change = [&](Vst::ParamID parameter, double value)
    {
        // The plugin only uses the last value in a block. Every value goes in at sample 0, where it replaces the one before it, so the list never has
        // to grow.
        int32 index{};
        m_changes.addParameterData(parameter, index)->addPoint(0, value, index);
    };

    bool has_changed{};
    for (std::uint32_t i{}; i < input->size(input); ++i)
    {
        auto *header = input->get(input, i);
        if (header->space_id != CLAP_CORE_EVENT_SPACE_ID || header->type != CLAP_EVENT_PARAM_VALUE)
        {
            continue;
        }

        auto &event = *(const clap_event_param_value_t *)header;
        if (event.param_id < PARAMETER_COUNT)
        {
            auto value = from_clap(event.param_id, event.value);
            change(event.param_id, value);
            m_values[event.param_id].store(value);
            m_has_changed[event.param_id].store(true);
            has_changed = true;
        }
    }

    if (has_changed)
    {
        m_host.request_callback(&m_host);
    }

    std::unique_lock lock{m_edits_mutex, std::try_to_lock};
    if (!lock.owns_lock())
    {
        return;
    }

    for (auto &&edit : m_edits)
    {
        if (edit.type == CLAP_EVENT_PARAM_VALUE)
        {
            change(edit.parameter, edit.value);
            clap_event_param_value_t event{
                .header     = {.size = sizeof(event), .time = 0, .space_id = CLAP_CORE_EVENT_SPACE_ID, .type = edit.type, .flags = 0},
                .param_id   = edit.parameter,
                .cookie     = nullptr,
                .note_id    = -1,
                .port_index = -1,
                .channel    = -1,
                .key        = -1,
                .value      = to_clap(edit.parameter, edit.value),
            };
            output->try_push(output, &event.header);
        }
        else
        {
            clap_event_param_gesture_t event{
                .header   = {.size = sizeof(event), .time = 0, .space_id = CLAP_CORE_EVENT_SPACE_ID, .type = edit.type, .flags = 0},
                .param_id = edit.parameter,
            };
            output->try_push(output, &event.header);
        }
    }

    m_edits.clear();
}

void ClapPlugin::update_controller()
{
    for (std::size_t i{}; i < PARAMETER_COUNT; ++i)
    {
        if (m_has_changed[i].exchange(false))
        {
            m_controller->setParamNormalized((Vst::ParamID)i, m_values[i].load());
        }
    }
}

constexpr clap_plugin_factory_t FACTORY{
    .get_plugin_count      = [](const clap_plugin_factory_t *) { return 1u; },
    .get_plugin_descriptor = [](const clap_plugin_factory_t *, std::uint32_t index) { return index == 0 ? &DESCRIPTOR : nullptr; },
    .create_plugin         = [](const clap_plugin_factory_t *, const clap_host_t *host, const char *id) -> const clap_plugin_t *
    {
        if (!clap_version_is_compatible(host->clap_version) || std::string_view{id} != DESCRIPTOR.id)
        {
            return nullptr;
        }

        // The host owns it now, and `destroy` deletes it.
        return std::make_unique<ClapPlugin>(host).release()->clap_plugin();
    },
};

} // namespace

} // namespace source_dsp

extern "C" const clap_plugin_entry_t clap_entry{
    .clap_version = CLAP_VERSION,
    .init =
        [](const char *)
    {
        if (!InitDll())
        {
            return false;
        }

        // A `.clap` is a single file without the VST3's folders, so the editor's layout comes from inside of it.
        VSTGUI::getPlatformFactory().asWin32Factory()->setResourceBasePath({});

        return true;
    },
    .deinit      = [] { ExitDll(); },
    .get_factory = [](const char *id) -> const void * { return std::string_view{id} == CLAP_PLUGIN_FACTORY_ID ? &source_dsp::FACTORY : nullptr; },
};
