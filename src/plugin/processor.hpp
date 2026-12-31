#pragma once

#include "change_checker.hpp"
#include "effect/catalog.hpp"
#include "effect/effect.hpp"
#include "effect/preset_values.hpp"
#include "engine/engine.hpp"
#include "engine/voice_codec.hpp"
#include "parameters.hpp"
#include "spectrum.hpp"

#include <base/source/timer.h>
#include <pluginterfaces/base/fplatform.h>
#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/base/smartpointer.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstmessage.h>
#include <pluginterfaces/vst/vsttypes.h>
#include <public.sdk/source/vst/utility/dataexchange.h>
#include <public.sdk/source/vst/vstaudioeffect.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

namespace source_dsp
{

// A piece of the plugin's output on its way to the editor's display.
struct DisplayBlock
{
    double                        sample_rate{};
    std::array<StereoFrame, 1024> frames{};
};

class Processor final : public Steinberg::Vst::AudioEffect
{
public:
    Processor();

    static Steinberg::FUnknown *create(void *) { return (Steinberg::Vst::IAudioProcessor *)new Processor{}; }

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown *context) override;
    Steinberg::tresult PLUGIN_API setBusArrangements(
        Steinberg::Vst::SpeakerArrangement *inputs,
        Steinberg::int32                    input_count,
        Steinberg::Vst::SpeakerArrangement *outputs,
        Steinberg::int32                    output_count
    ) override;

    // Hosts call this before they start the audio, so loading here never blocks it.
    Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup &setup) override;

    Steinberg::tresult PLUGIN_API setActive(Steinberg::TBool state) override;

    // FL Studio turns this off and right back on to cut off echoes and reverb. Hosts can do it on the audio thread, so this has to be quick.
    Steinberg::tresult PLUGIN_API setProcessing(Steinberg::TBool state) override;

    // The engine's blocks, the resampling and the voice codecs. The low quality rates and Half-Life's rooms add about 2 ms each, which isn't in here.
    Steinberg::uint32 PLUGIN_API getLatencySamples() override;

    Steinberg::uint32 PLUGIN_API  getTailSamples() override { return Steinberg::Vst::kInfiniteTail; }
    Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData &data) override;
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream *stream) override;
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream *stream) override;
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage *message) override;
    Steinberg::tresult PLUGIN_API connect(Steinberg::Vst::IConnectionPoint *other) override;
    Steinberg::tresult PLUGIN_API disconnect(Steinberg::Vst::IConnectionPoint *other) override;

private:
    // `direct` keeps the input's own stereo sound. `left` and `right` are for a mono mix of it, which is placed around the player.
    struct Levels
    {
        float direct = 1.0f;
        float left{};
        float right{};
        float input  = 1.0f;
        float mix    = 1.0f;
        float output = 1.0f;
    };

    void reset();
    void clear_sound();

    // Clears the sound, but plays its next 10 ms into `m_stopped_sound` first. Cutting it off right away would click.
    void stop_sound();

    // Plays the sound through everything, dry and wet.
    void play(const float *const *inputs, float *const *outputs, std::size_t frame_count);

    auto           plain(Parameter parameter) const noexcept { return to_plain(parameter, m_values[parameter].load()); }
    std::size_t    preset_slot() const noexcept;
    Levels         target_levels() const;
    std::size_t    dry_delay() const;
    double         delay_milliseconds() const noexcept;
    EffectSettings effect_settings() const;
    void           report_voice(double is_on, double codec) noexcept;
    void           send_to_display(const float *const *outputs, std::size_t frame_count);

    ParameterValues values() const noexcept;
    void            set_values(const ParameterValues &values) noexcept;

    // Replaces all the changed presets with a project's. Ones that the engine refuses go back to their own values. The editor asks for those with
    // `PROJECT_MESSAGE`, since it doesn't have the project yet.
    void load_edits(const std::vector<PresetEdit> &edits);

    void change_preset(const PresetChange &change);

    // This runs on the checker's thread.
    void check_change(const PresetChange &change);

    void report_rejected_changes();

    // Tells the editor which values a preset has now, and why they aren't the ones it sent.
    void send_kept_values(std::size_t slot, PresetCheck result);

    void find_preset_values();

    // Returns nothing while the position is off.
    std::optional<SoundPosition> sound_position() const noexcept;

    // Hosts can load a project while the audio thread plays.
    std::array<std::atomic<double>, PARAMETER_COUNT> m_values{};

    double                   m_tempo = 120.0;
    std::unique_ptr<Effect>  m_effect{};
    std::shared_ptr<Catalog> m_catalog{};

    // The audio thread only tries to lock this, so it never waits. If it can't, it keeps the changed values that it found last, or uses the preset's
    // own after a change of preset.
    std::mutex              m_edits_mutex{};
    std::vector<PresetEdit> m_edits{};

    // The editor doesn't know about these yet.
    std::map<std::size_t, PresetCheck> m_rejected_slots{};

    // These couldn't be checked, so they don't play. Saving still keeps them. They use the same mutex.
    std::set<std::size_t> m_unchecked_slots{};

    PresetChecker               m_preset_checker{};
    std::optional<PresetValues> m_preset_values{};
    std::size_t                 m_preset_values_slot{};
    std::atomic<bool>           m_is_comparing{};

    // The project's preset while it can't be used here. Saving keeps it until another one is picked.
    PresetIdentity    m_lost_preset{};
    std::atomic<bool> m_is_preset_lost{};

    Levels                            m_levels{};
    std::array<std::vector<float>, 2> m_dry{};
    std::size_t                       m_dry_position{};
    std::size_t                       m_dry_delay{};

    // Whether anything has played since the sound was last cleared.
    bool m_has_played{};

    std::chrono::steady_clock::time_point m_stop_time{};

    // Whether the next block has to stop the old sound first.
    bool m_is_stopping{};

    // The old sound fading out after a stop, and how much of it has been played. It gets added to the new sound, so a note right after the stop
    // starts as usual.
    std::array<std::vector<float>, 2> m_stopped_sound{};
    std::size_t                       m_stopped_position{};

    std::chrono::steady_clock::duration m_load_time{};

    // The voice settings that the reported latency is for. Hosts ask for it on another thread, sometimes before the audio thread has the change.
    std::atomic<bool>       m_has_reported_voice{};
    std::atomic<VoiceCodec> m_reported_codec{};

    Steinberg::Vst::DataExchangeHandler m_display;
    std::atomic<bool>                   m_is_display_open{};
    std::size_t                         m_display_position{};

    // Only runs while changes are being checked, since messages can't be sent from the checker's thread.
    Steinberg::TimerCallback          m_check_callback{[this](auto &&) { report_rejected_changes(); }};
    Steinberg::IPtr<Steinberg::Timer> m_check_timer{};

    // This uses the members above on its own thread, so it has to be the last one.
    ChangeChecker m_change_checker{[this](auto &&change) { check_change(change); }};
};

} // namespace source_dsp
