#pragma once

#include "block.hpp"
#include "catalog.hpp"
#include "chain_builder.hpp"
#include "delay.hpp"
#include "effect_order.hpp"
#include "engine/engine.hpp"
#include "engine/voice_codec.hpp"
#include "fading_chain.hpp"
#include "fading_slot.hpp"
#include "input_history.hpp"
#include "low_rates.hpp"
#include "quality.hpp"
#include "rack.hpp"
#include "utility.hpp"
#include "voice.hpp"

#include <CDSPResampler.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace source_dsp
{

struct EffectSettings
{
    // A slot in `Catalog`.
    std::size_t preset{};

    // Changed values for that preset, or nothing to use its own. They have to pass `PresetChecker` first.
    std::optional<PresetValues> preset_values{};

    DelaySettings   delay{};
    RackSettings    rack{};
    QualitySettings quality{};
    VoiceSettings   voice{};

    // Mixes the preset in like the game does for a sound at this position. Without it, the sound only goes through the preset.
    std::optional<SoundPosition> position{};

    EffectOrder order = DEFAULT_EFFECT_ORDER;

    // Decides everything random, like the modulation in some presets and which voice packets get lost.
    std::uint32_t seed = DEFAULT_SEED;
};

using ChannelPointers      = std::array<float *, 2>;
using ConstChannelPointers = std::array<const float *, 2>;

// Runs the engine at any host sample rate and block size. The output is only the effect. It's late by `latency`, plus the delays below for some
// settings.
class Effect
{
    // Only `load` can make one of these, so only it can call the constructor.
    struct Key
    {
        explicit Key() = default;
    };

public:
    explicit Effect(Key) noexcept {}

    // Finds the installed games. This and `prepare` are slow and allocate, so never call them on an audio thread.
    [[nodiscard]] static std::expected<std::unique_ptr<Effect>, std::string> load();

    Effect(const Effect &)             = delete;
    Effect &operator= (const Effect &) = delete;

    // Starts over from silence. While offline, `process` can take as long as it needs.
    void prepare(double sample_rate, const EffectSettings &settings, bool is_offline = false);

    // Starts over from silence with the settings from `set`. Call `prepare` first. This is quick enough for an audio thread.
    void clear();

    auto latency() const noexcept { return m_latency; }

    // How much later than `latency` the sound is because of these settings, or the preset that's playing.
    auto         room_delay() const noexcept { return to_host_samples(LowRates::DELAY_FRAMES); }
    auto         preset_delay() const noexcept { return is_room(m_playing.preset) && m_chain && m_chain->is_playing() ? room_delay() : 0; }
    auto         quality_delay(const QualitySettings &settings) const noexcept { return to_host_samples(Quality::delay_frames(settings)); }
    std::int32_t voice_delay(const VoiceSettings &settings) const noexcept
    {
        // Without its codec, the sound goes straight through.
        return m_voice_codecs->has(settings.codec) ? to_host_samples(Voice::delay_frames(settings)) : 0;
    }

    auto &catalog() const noexcept { return *m_catalog; }

    // Returns how loud the game would play a mono sound on each side.
    auto volume_at(const SoundPosition &position) { return m_engine->volume_at(position); }

    void set(const EffectSettings &settings) noexcept { m_settings = settings; }
    void process(ConstChannelPointers input, ChannelPointers output, std::size_t frame_count);

private:
    std::int32_t to_host_samples(std::size_t frame_count) const noexcept;

    void push(ConstChannelPointers input, std::size_t frame_count);
    void restart_random();
    void run_block();

    // To change the order without a click, this fades to silence everywhere the sound is about to take another path, and back in on the next block.
    // The effects keep running the whole time, so echoes and reverb don't get cut off.
    void run_effects();

    void         run_step(EffectStep step);
    void         process_preset();
    std::int32_t engine_preset() const;

    // Slots copy their preset when they start, so this doesn't change one that's playing.
    void write_preset();

    const PresetValues &preset_values() const;
    float               room_level() const;

    bool is_room(std::size_t preset) const noexcept { return (*m_catalog)[preset].is_room; }

    // What `m_chain` should play. If the engine plays the preset, that's nothing.
    ChainSettings chain_settings() const;

    // Starts over from silence.
    void restart_chain(bool can_wait);

    void update_chain();

    std::shared_ptr<Catalog>     m_catalog{};
    std::shared_ptr<VoiceCodecs> m_voice_codecs{};

    std::unique_ptr<Engine> m_engine{};
    std::unique_ptr<Engine> m_rack_engine{};
    std::unique_ptr<Engine> m_delay_engine{};
    EffectSettings          m_settings{};
    std::uint32_t           m_seed = DEFAULT_SEED;
    std::int32_t            m_latency{};
    double                  m_sample_rate = ENGINE_SAMPLE_RATE;

    std::array<std::unique_ptr<r8b::CDSPResampler16>, 2> m_input_resamplers{};
    std::array<std::unique_ptr<r8b::CDSPResampler16>, 2> m_output_resamplers{};
    std::array<std::array<double, BLOCK_FRAMES>, 2>      m_scratch{};
    std::array<std::vector<float>, 2>                    m_output{};
    Block                                                m_block{};
    std::size_t                                          m_block_size{};

    // Which steps get their sound from somewhere new. The last one is for the output.
    using Changes = std::array<bool, EFFECT_STEP_COUNT + 1>;

    static Changes changes_between(const EffectOrder &before, const EffectOrder &after);

    EffectOrder m_order = DEFAULT_EFFECT_ORDER;
    Changes     m_fades_in{};

    std::optional<FadingSlot> m_preset_slot{};
    PresetValues              m_preset_values{};
    float                     m_room_level = 1.0f;

    // For `m_chain_builder`, which reads it from its own thread.
    InputHistory m_history{ChainBuilder::HISTORY_BLOCKS};

    // Source 2's graphs and Half-Life's rooms play in these, after the engine, which then has nothing to do.
    std::unique_ptr<ChainBuilder> m_chain_builder{};
    std::optional<FadingChain>    m_chain{};
    ChainSettings                 m_playing{};
    bool                          m_is_offline{};

    // The end of the last block before the preset, since rooms are late.
    std::array<StereoSample, LowRates::DELAY_FRAMES> m_last_dry{};
    bool                                             m_is_dry_late{};

    std::optional<Delay>   m_delay{};
    std::optional<Rack>    m_rack{};
    std::optional<Quality> m_quality{};
    std::optional<Voice>   m_voice{};
};

} // namespace source_dsp
