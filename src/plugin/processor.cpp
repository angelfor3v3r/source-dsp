#include "processor.hpp"

#include "effect/catalog.hpp"
#include "effect/delay.hpp"
#include "effect/effect.hpp"
#include "effect/effect_order.hpp"
#include "effect/filter.hpp"
#include "effect/low_rates.hpp"
#include "effect/preset_values.hpp"
#include "effect/tremolo.hpp"
#include "engine/engine.hpp"
#include "engine/voice_codec.hpp"
#include "parameters.hpp"
#include "utility.hpp"

#include <base/source/timer.h>
#include <pluginterfaces/base/fplatform.h>
#include <pluginterfaces/base/fstrdefs.h>
#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/base/smartpointer.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstdataexchange.h>
#include <pluginterfaces/vst/ivstmessage.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <pluginterfaces/vst/vstspeaker.h>
#include <pluginterfaces/vst/vsttypes.h>
#include <public.sdk/source/vst/utility/dataexchange.h>
#include <public.sdk/source/vst/vstaudioeffect.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <ratio>
#include <set>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

using namespace Steinberg;

namespace source_dsp
{

namespace
{

constexpr std::size_t CHUNK_FRAMES = 512;

// Enough for half a second at 48 kHz, in case the editor is busy. Sound that doesn't fit is only missing from the display.
constexpr uint32 DISPLAY_BLOCK_COUNT = 24;

constexpr uint32 CHECK_TIMER_MILLISECONDS = 20;

// How long a host can stop for and still get a fade.
constexpr std::chrono::milliseconds LONGEST_FADED_BREAK{50};

// 10 ms, in samples.
auto fade_out_length(double sample_rate) noexcept
{
    return (std::size_t)(sample_rate / 100.0);
}

} // namespace

Processor::Processor() :
    m_display{
        this,
        [](Vst::DataExchangeHandler::Config &config, const Vst::ProcessSetup &)
        {
            config = {.blockSize = sizeof(DisplayBlock), .numBlocks = DISPLAY_BLOCK_COUNT};

            return true;
        },
    }
{
    setControllerClass(CONTROLLER_UID);
    set_values(default_values());
}

tresult PLUGIN_API Processor::initialize(FUnknown *context)
{
    auto result = AudioEffect::initialize(context);
    if (result != kResultOk)
    {
        return result;
    }

    auto start  = std::chrono::steady_clock::now();
    m_catalog   = Catalog::shared();
    m_load_time = std::chrono::steady_clock::now() - start;

    // Two new copies shouldn't use the same random numbers. Opening a project replaces this with the saved seed.
    auto                         &range = PARAMETER_RANGES[Parameter::Seed];
    std::random_device            device{};
    std::uniform_int_distribution seed{(std::int32_t)range.minimum, (std::int32_t)range.maximum};
    m_values[Parameter::Seed].store(to_normalized(Parameter::Seed, seed(device)));

    addAudioInput(STR16("Input"), Vst::SpeakerArr::kStereo);
    addAudioOutput(STR16("Output"), Vst::SpeakerArr::kStereo);

    return kResultOk;
}

tresult PLUGIN_API
Processor::setBusArrangements(Vst::SpeakerArrangement *inputs, int32 input_count, Vst::SpeakerArrangement *outputs, int32 output_count)
{
    if (input_count != 1 || output_count != 1 || inputs[0] != Vst::SpeakerArr::kStereo || outputs[0] != Vst::SpeakerArr::kStereo)
    {
        return kResultFalse;
    }

    return AudioEffect::setBusArrangements(inputs, input_count, outputs, output_count);
}

tresult PLUGIN_API Processor::setupProcessing(Vst::ProcessSetup &setup)
{
    auto result = AudioEffect::setupProcessing(setup);
    if (result != kResultOk)
    {
        return result;
    }

    bool is_loading = m_effect == nullptr;
    auto start      = std::chrono::steady_clock::now();
    if (is_loading)
    {
        auto effect = Effect::load();
        if (!effect)
        {
            sendTextMessage(effect.error().c_str());

            return kResultOk;
        }

        m_effect = std::move(effect.value());
        sendTextMessage(m_catalog->game_message().c_str());
    }

    reset();

    if (is_loading)
    {
        m_load_time  += std::chrono::steady_clock::now() - start;
        auto message  = owned(allocateMessage());
        if (message != nullptr)
        {
            message->setMessageID(LOADED_MESSAGE);
            message->getAttributes()->setFloat(MILLISECONDS_ATTRIBUTE, std::chrono::duration<double, std::milli>{m_load_time}.count());
            sendMessage(message);
        }
    }

    return kResultOk;
}

tresult PLUGIN_API Processor::setActive(TBool state)
{
    // Clear the old sound and start with the current settings, which can be newer than `setupProcessing`.
    if (state != 0 && m_effect != nullptr)
    {
        reset();
    }

    m_display_position = 0;
    if (state != 0)
    {
        m_display.onActivate(processSetup);
    }
    else
    {
        m_display.onDeactivate();
    }

    return AudioEffect::setActive(state);
}

tresult PLUGIN_API Processor::setProcessing(TBool state)
{
    if (state != 0)
    {
        m_is_stopping = m_has_played;
    }
    else if (!m_is_stopping)
    {
        m_stop_time = std::chrono::steady_clock::now();
    }

    return kResultOk;
}

tresult PLUGIN_API Processor::connect(Vst::IConnectionPoint *other)
{
    auto result = AudioEffect::connect(other);
    if (result == kResultOk)
    {
        m_display.onConnect(other, getHostContext());
    }

    return result;
}

tresult PLUGIN_API Processor::disconnect(Vst::IConnectionPoint *other)
{
    m_display.onDisconnect(other);

    return AudioEffect::disconnect(other);
}

tresult PLUGIN_API Processor::process(Vst::ProcessData &data)
{
    if (data.inputParameterChanges != nullptr)
    {
        for (int32 i{}; i < data.inputParameterChanges->getParameterCount(); ++i)
        {
            auto *queue = data.inputParameterChanges->getParameterData(i);
            if (queue == nullptr || queue->getParameterId() >= PARAMETER_COUNT)
            {
                continue;
            }

            int32           sample_offset{};
            Vst::ParamValue value{};
            if (queue->getPoint(queue->getPointCount() - 1, sample_offset, value) == kResultTrue && std::isfinite(value))
            {
                m_values[queue->getParameterId()].store(std::clamp(value, 0.0, 1.0));
                if (preset_slot() != 0)
                {
                    m_is_preset_lost.store(false);
                }
            }
        }
    }

    // Hosts send empty blocks when they only have parameter changes.
    if (data.numSamples <= 0 || data.numInputs < 1 || data.numOutputs < 1)
    {
        return kResultOk;
    }

    auto **inputs      = data.inputs[0].channelBuffers32;
    auto **outputs     = data.outputs[0].channelBuffers32;
    auto   frame_count = (std::size_t)data.numSamples;

    // There's no effect to mix in without the engine, so pass the sound through.
    if (m_effect == nullptr)
    {
        for (std::size_t i{}; i < 2; ++i)
        {
            std::copy_n(inputs[i], frame_count, outputs[i]);
        }

        return kResultOk;
    }

    if (data.processContext != nullptr && (data.processContext->state & Vst::ProcessContext::kTempoValid) != 0 && data.processContext->tempo > 0.0)
    {
        m_tempo = data.processContext->tempo;
    }

    find_preset_values();
    m_effect->set(effect_settings());
    if (m_is_stopping)
    {
        // After a longer break, the sound has already stopped, and a fade would bring it back for a moment.
        if (std::chrono::steady_clock::now() - m_stop_time < LONGEST_FADED_BREAK)
        {
            stop_sound();
        }
        else
        {
            clear_sound();
        }
    }

    m_has_played = true;
    play(inputs, outputs, frame_count);
    for (std::size_t i{}; i < 2; ++i)
    {
        auto count = std::min(frame_count, m_stopped_sound[i].size() - m_stopped_position);
        std::transform(outputs[i], outputs[i] + count, m_stopped_sound[i].begin() + (std::ptrdiff_t)m_stopped_position, outputs[i], std::plus{});
    }

    m_stopped_position = std::min(m_stopped_position + frame_count, m_stopped_sound[0].size());

    data.outputs[0].silenceFlags = 0;
    send_to_display(outputs, frame_count);

    return kResultOk;
}

tresult PLUGIN_API Processor::setState(IBStream *stream)
{
    auto state = read_state(stream);
    if (!state)
    {
        return kResultFalse;
    }

    select_saved_preset(state.value(), *m_catalog);
    set_values(state->values);
    report_voice(state->values[Parameter::VoiceOn], state->values[Parameter::VoiceCodecType]);

    bool is_lost = state->preset && preset_slot() == 0;
    if (is_lost)
    {
        m_lost_preset = std::move(state->preset.value());
    }

    m_is_preset_lost.store(is_lost);

    // Changes from before this don't matter anymore, but they'd be using the same checker.
    m_change_checker.wait();
    load_edits(state->edits);

    return kResultOk;
}

tresult PLUGIN_API Processor::getState(IBStream *stream)
{
    // The newest change should be saved too.
    m_change_checker.wait();

    auto &preset = (*m_catalog)[preset_slot()].identity;

    return write_state(stream, {.values = values(), .preset = m_is_preset_lost.load() ? m_lost_preset : preset, .edits = m_edits}) ? kResultOk
                                                                                                                                   : kResultFalse;
}

ParameterValues Processor::values() const noexcept
{
    ParameterValues values{};
    std::ranges::transform(m_values, values.begin(), [](auto &&value) { return value.load(); });

    return values;
}

void Processor::set_values(const ParameterValues &values) noexcept
{
    for (std::size_t i{}; i < values.size(); ++i)
    {
        m_values[i].store(values[i]);
    }
}

void Processor::load_edits(const std::vector<PresetEdit> &edits)
{
    auto                               checked = clean_edits(*m_catalog, edits);
    std::map<std::size_t, PresetCheck> rejected{};
    std::set<std::size_t>              unchecked{};
    for (std::size_t slot = 1; slot < PRESET_SLOT_COUNT && !checked.empty(); ++slot)
    {
        auto &preset = (*m_catalog)[slot];
        auto *values = preset.is_available ? find_edit(checked, preset) : nullptr;
        if (values == nullptr)
        {
            continue;
        }

        auto result = m_preset_checker.check(*m_catalog, slot, *values);
        if (result == PresetCheck::Refused)
        {
            store_edit(checked, preset, preset.effects.values);
            rejected.emplace(slot, result);
        }
        else if (result == PresetCheck::Unavailable)
        {
            unchecked.emplace(slot);
        }
    }

    std::scoped_lock lock{m_edits_mutex};
    m_edits           = std::move(checked);
    m_rejected_slots  = std::move(rejected);
    m_unchecked_slots = std::move(unchecked);
}

void Processor::change_preset(const PresetChange &change)
{
    auto &preset = (*m_catalog)[change.slot];
    if (!preset.is_available)
    {
        // Nothing can play it, so there's nothing to check. Saving still has to know.
        std::scoped_lock lock{m_edits_mutex};
        store_edit(m_edits, preset, change.values);

        return;
    }

    m_change_checker.add({.slot = change.slot, .values = clean_values(preset.effects, change.values)});
    if (m_check_timer == nullptr)
    {
        m_check_timer = owned(Timer::create(&m_check_callback, CHECK_TIMER_MILLISECONDS));
    }
}

void Processor::check_change(const PresetChange &change)
{
    auto &preset = (*m_catalog)[change.slot];
    auto  result = change.values == preset.effects.values ? PresetCheck::Works : m_preset_checker.check(*m_catalog, change.slot, change.values);
    std::scoped_lock lock{m_edits_mutex};
    if (result == PresetCheck::Works)
    {
        store_edit(m_edits, preset, change.values);
        m_rejected_slots.erase(change.slot);
        m_unchecked_slots.erase(change.slot);
    }
    else
    {
        m_rejected_slots.insert_or_assign(change.slot, result);
    }
}

void Processor::report_rejected_changes()
{
    // While a knob still moves, its next value could be fine.
    if (!m_change_checker.is_done())
    {
        return;
    }

    m_check_timer = nullptr;
    for (auto &&[slot, result] : std::exchange(m_rejected_slots, {}))
    {
        send_kept_values(slot, result);
    }
}

void Processor::send_kept_values(std::size_t slot, PresetCheck result)
{
    auto message = owned(allocateMessage());
    if (message == nullptr)
    {
        return;
    }

    auto &preset = (*m_catalog)[slot];
    auto *kept   = find_edit(m_edits, preset);
    write_preset_message(message, {.slot = slot, .values = kept != nullptr ? *kept : preset.effects.values, .result = result});
    sendMessage(message);
}

std::size_t Processor::preset_slot() const noexcept
{
    return (std::size_t)std::lround(plain(Parameter::PresetIndex));
}

void Processor::find_preset_values()
{
    auto             slot = preset_slot();
    std::unique_lock lock{m_edits_mutex, std::try_to_lock};
    if (lock.owns_lock())
    {
        bool  is_original = m_is_comparing.load() || m_unchecked_slots.contains(slot);
        auto *values      = is_original ? nullptr : find_edit(m_edits, (*m_catalog)[slot]);
        m_preset_values   = values != nullptr ? std::optional{*values} : std::nullopt;
    }
    else if (slot != m_preset_values_slot)
    {
        m_preset_values = {};
    }

    m_preset_values_slot = slot;
}

void Processor::clear_sound()
{
    m_effect->clear();

    for (auto &&channel : m_dry)
    {
        std::ranges::fill(channel, 0.0f);
    }

    m_has_played       = false;
    m_is_stopping      = false;
    m_stopped_position = m_stopped_sound[0].size();
}

void Processor::play(const float *const *inputs, float *const *outputs, std::size_t frame_count)
{
    auto   target = target_levels();
    Levels step{
        .direct = (target.direct - m_levels.direct) / (float)frame_count,
        .left   = (target.left - m_levels.left) / (float)frame_count,
        .right  = (target.right - m_levels.right) / (float)frame_count,
        .input  = (target.input - m_levels.input) / (float)frame_count,
        .mix    = (target.mix - m_levels.mix) / (float)frame_count,
        .output = (target.output - m_levels.output) / (float)frame_count,
    };

    // The dry sound has to wait as long as the effect does. A change fades from one place in the past to the other.
    auto dry_delay = this->dry_delay();

    std::array<std::array<float, CHUNK_FRAMES>, 2> dry{};
    std::array<std::array<float, CHUNK_FRAMES>, 2> wet{};
    for (std::size_t position{}; position < frame_count; position += CHUNK_FRAMES)
    {
        auto count = std::min(CHUNK_FRAMES, frame_count - position);

        // The output can be the same memory as the input, so read everything first.
        for (std::size_t i{}; i < count; ++i)
        {
            m_levels.direct += step.direct;
            m_levels.left   += step.left;
            m_levels.right  += step.right;
            m_levels.input  += step.input;

            // Like in the game, the sound is placed first, so the room's reverb and the echoes follow it.
            auto       left  = inputs[0][position + i];
            auto       right = inputs[1][position + i];
            auto       mono  = (left + right) * 0.5f;
            std::array placed{left * m_levels.direct + mono * m_levels.left, right * m_levels.direct + mono * m_levels.right};

            auto size     = m_dry[0].size();
            auto old_dry  = (m_dry_position + size - m_dry_delay) % size;
            auto new_dry  = (m_dry_position + size - dry_delay) % size;
            auto progress = (float)(position + i + 1) / (float)frame_count;
            for (std::size_t j{}; j < 2; ++j)
            {
                m_dry[j][m_dry_position] = placed[j];
                wet[j][i]                = placed[j] * m_levels.input;
                dry[j][i]                = std::lerp(m_dry[j][old_dry], m_dry[j][new_dry], progress);
            }

            m_dry_position = (m_dry_position + 1) % size;
        }

        m_effect->process({wet[0].data(), wet[1].data()}, {wet[0].data(), wet[1].data()}, count);

        for (std::size_t i{}; i < count; ++i)
        {
            m_levels.mix    += step.mix;
            m_levels.output += step.output;
            for (std::size_t j{}; j < 2; ++j)
            {
                outputs[j][position + i] = std::lerp(dry[j][i], wet[j][i], m_levels.mix) * m_levels.output;
            }
        }
    }

    m_levels    = target;
    m_dry_delay = dry_delay;
}

void Processor::stop_sound()
{
    // Another stop could've been a moment ago, so keep what's left of that one.
    auto length = m_stopped_sound[0].size();
    for (auto &&channel : m_stopped_sound)
    {
        auto end = std::shift_left(channel.begin(), channel.end(), (std::ptrdiff_t)m_stopped_position);
        std::fill(end, channel.end(), 0.0f);
    }

    for (std::size_t position{}; position < length; position += CHUNK_FRAMES)
    {
        auto count = std::min(CHUNK_FRAMES, length - position);

        std::array<std::array<float, CHUNK_FRAMES>, 2> sound{};
        std::array                                     channels{sound[0].data(), sound[1].data()};
        play(channels.data(), channels.data(), count);
        for (std::size_t i{}; i < 2; ++i)
        {
            for (std::size_t j{}; j < count; ++j)
            {
                m_stopped_sound[i][position + j] += sound[i][j] * (float)(length - position - j) / (float)length;
            }
        }
    }

    clear_sound();
    m_stopped_position = 0;
}

void Processor::reset()
{
    m_has_played  = false;
    m_is_stopping = false;

    for (auto &&channel : m_stopped_sound)
    {
        channel.assign(fade_out_length(processSetup.sampleRate), 0.0f);
    }

    m_stopped_position = m_stopped_sound[0].size();

    find_preset_values();
    m_effect->prepare(processSetup.sampleRate, effect_settings(), processSetup.processMode == Vst::kOffline);

    m_levels       = target_levels();
    m_dry_position = 0;
    m_dry_delay    = dry_delay();

    std::int32_t voice_delay = std::max(
        m_effect->voice_delay({.is_on = true, .codec = VoiceCodec::Celt}), m_effect->voice_delay({.is_on = true, .codec = VoiceCodec::Speex})
    );
    std::int32_t longest_delay =
        m_effect->latency() + m_effect->room_delay() + m_effect->quality_delay({.is_on = true, .rate = SoundRate::Khz11}) + voice_delay;
    for (auto &&channel : m_dry)
    {
        channel.assign((std::size_t)longest_delay + 1, 0.0f);
    }
}

uint32 PLUGIN_API Processor::getLatencySamples()
{
    return m_effect != nullptr
             ? (uint32)(m_effect->latency() + m_effect->voice_delay({.is_on = m_has_reported_voice.load(), .codec = m_reported_codec.load()}))
             : 0;
}

void Processor::send_to_display(const float *const *outputs, std::size_t frame_count)
{
    if (!m_is_display_open.load())
    {
        return;
    }

    for (std::size_t position{}; position < frame_count;)
    {
        // This keeps returning the same block until it's sent, and none when the editor is too far behind.
        auto block = m_display.getCurrentOrNewBlock();
        if (block.blockID == Vst::InvalidDataExchangeBlockID)
        {
            return;
        }

        auto &display_block = *(DisplayBlock *)block.data;
        auto  count         = std::min(frame_count - position, display_block.frames.size() - m_display_position);
        for (std::size_t i{}; i < count; ++i)
        {
            display_block.frames[m_display_position + i] = {.left = outputs[0][position + i], .right = outputs[1][position + i]};
        }

        position           += count;
        m_display_position += count;
        if (m_display_position == display_block.frames.size())
        {
            display_block.sample_rate = processSetup.sampleRate;
            m_display_position        = 0;
            m_display.sendCurrentBlock();
        }
    }
}

tresult PLUGIN_API Processor::notify(Vst::IMessage *message)
{
    std::string_view name = message != nullptr ? message->getMessageID() : "";
    double           is_on{};
    if (name == DISPLAY_MESSAGE)
    {
        auto result = message->getAttributes()->getFloat(ON_ATTRIBUTE, is_on);
        m_is_display_open.store(is_on >= 0.5);

        return result;
    }

    if (name == COMPARE_MESSAGE)
    {
        auto result = message->getAttributes()->getFloat(ON_ATTRIBUTE, is_on);
        m_is_comparing.store(is_on >= 0.5);

        return result;
    }

    if (name == PROJECT_MESSAGE)
    {
        // The checker's thread uses the same lists.
        m_change_checker.wait();
        report_rejected_changes();
        for (auto &&slot : m_unchecked_slots)
        {
            send_kept_values(slot, PresetCheck::Unavailable);
        }

        return kResultOk;
    }

    auto change = read_preset_message(message);
    if (change)
    {
        change_preset(change.value());

        return kResultOk;
    }

    if (name != VOICE_MESSAGE)
    {
        return AudioEffect::notify(message);
    }

    double codec{};
    if (message->getAttributes()->getFloat(VOICE_ON_ATTRIBUTE, is_on) != kResultTrue
        || message->getAttributes()->getFloat(VOICE_CODEC_ATTRIBUTE, codec) != kResultTrue)
    {
        return kResultFalse;
    }

    report_voice(is_on, codec);

    return kResultOk;
}

void Processor::report_voice(double is_on, double codec) noexcept
{
    m_has_reported_voice.store(is_on >= 0.5);
    m_reported_codec.store((VoiceCodec)std::lround(to_plain(Parameter::VoiceCodecType, codec)));
}

std::size_t Processor::dry_delay() const
{
    // Keep the dry sound late while bypassed, since the host still compensates for the latency.
    auto         settings = effect_settings();
    std::int32_t extra    = plain(Parameter::Bypass) >= 0.5 ? 0 : m_effect->quality_delay(settings.quality) + m_effect->preset_delay();
    std::int32_t delay    = m_effect->latency() + extra + m_effect->voice_delay(settings.voice);

    return (std::size_t)delay;
}

Processor::Levels Processor::target_levels() const
{
    if (plain(Parameter::Bypass) >= 0.5)
    {
        return {.mix = 0.0f};
    }

    Levels levels{
        .input  = (float)to_linear(plain(Parameter::InputGain)),
        .mix    = (float)(plain(Parameter::Mix) / 100.0),
        .output = (float)to_linear(plain(Parameter::OutputGain)),
    };
    auto position = sound_position();
    if (position)
    {
        auto volume   = m_effect->volume_at(position.value());
        levels.direct = 0.0f;
        levels.left   = volume.left;
        levels.right  = volume.right;
    }

    return levels;
}

std::optional<SoundPosition> Processor::sound_position() const noexcept
{
    auto mode = std::lround(plain(Parameter::PositionMode));
    if (mode == 0)
    {
        return {};
    }

    return SoundPosition{
        .degrees        = (float)plain(Parameter::PositionAngle),
        .distance       = (float)plain(Parameter::PositionDistance),
        .decibels       = (float)plain(Parameter::PositionLoudness),
        .has_headphones = mode == 2,
    };
}

double Processor::delay_milliseconds() const noexcept
{
    if (plain(Parameter::DelaySync) < 0.5)
    {
        return plain(Parameter::DelayTime);
    }

    // There are four steps in a beat.
    return std::round(plain(Parameter::DelaySteps)) / TICKS_PER_STEP * 60000.0 / m_tempo / 4.0;
}

EffectSettings Processor::effect_settings() const
{
    auto delay_mode = (DelayMode)std::lround(plain(Parameter::DelayType));

    std::array<double, EFFECT_STEP_COUNT> places{};
    std::ranges::transform(
        std::span{m_values}.subspan<Parameter::QualityPlace, EFFECT_STEP_COUNT>(), places.begin(), [](auto &&value) { return value.load(); }
    );

    return {
        .preset        = preset_slot(),
        .preset_values = m_preset_values,
        .delay =
            {
                .mode              = delay_mode,
                .time_milliseconds = (float)delay_milliseconds(),
                .feedback          = (float)(plain(Parameter::DelayFeedback) / 100.0),
                .filter            = (DelayFilter)std::lround(plain(Parameter::DelayFilterType)),
                .tone_hertz        = (float)plain(Parameter::DelayTone),
                .pan               = (float)(plain(delay_mode == DelayMode::PingPong ? Parameter::DelayPingPongPan : Parameter::DelayPan) / 100.0),
                .sample_rate       = (float)plain(Parameter::DelaySampleRate),
                .bits              = (std::int32_t)std::lround(plain(Parameter::DelayBits)),
                .diffusion         = (float)(plain(Parameter::DelayDiffusion) / 100.0),
                .chorus            = (float)(plain(Parameter::DelayChorus) / 100.0),
                .drive_decibels    = (float)plain(Parameter::DelayDrive),
                .mix               = (float)(plain(Parameter::DelayMix) / 100.0),
            },
        .rack =
            {
                .has_distortion       = plain(Parameter::DistortionOn) >= 0.5,
                .drive_decibels       = (float)plain(Parameter::DistortionDrive),
                .distortion_mix       = (float)(plain(Parameter::DistortionMix) / 100.0),
                .has_pitch            = plain(Parameter::PitchOn) >= 0.5,
                .semitones            = (float)plain(Parameter::PitchShift),
                .slice_milliseconds   = (float)plain(Parameter::PitchSlice),
                .has_chorus           = plain(Parameter::ChorusOn) >= 0.5,
                .chorus_rate          = (float)plain(Parameter::ChorusRate),
                .chorus_mix           = (float)(plain(Parameter::ChorusMix) / 100.0),
                .has_reverb           = plain(Parameter::ReverbOn) >= 0.5,
                .reverb_size          = (float)plain(Parameter::ReverbSize),
                .reverb_decay         = (float)(plain(Parameter::ReverbDecay) / 100.0),
                .reverb_tone          = (float)plain(Parameter::ReverbTone),
                .reverb_mix           = (float)(plain(Parameter::ReverbMix) / 100.0),
                .has_gate             = plain(Parameter::GateOn) >= 0.5,
                .gate_decibels        = (float)plain(Parameter::GateThreshold),
                .attack_milliseconds  = (float)plain(Parameter::GateAttack),
                .release_milliseconds = (float)plain(Parameter::GateRelease),
                .has_filter           = plain(Parameter::FilterOn) >= 0.5,
                .filter_kind          = (FilterKind)std::lround(plain(Parameter::FilterType)),
                .cutoff_hertz         = (float)plain(Parameter::FilterCutoff),
                .filter_slope         = (Slope)std::lround(plain(Parameter::FilterSlope)),
                .has_tremolo          = plain(Parameter::TremoloOn) >= 0.5,
                .tremolo_waveform     = (Waveform)std::lround(plain(Parameter::TremoloWave)),
                .tremolo_rate         = (float)plain(Parameter::TremoloRate),
                .tremolo_depth        = (float)(plain(Parameter::TremoloDepth) / 100.0),
                .has_diffusor         = plain(Parameter::DiffuseOn) >= 0.5,
                .diffusor_size        = (float)(plain(Parameter::DiffuseSize) / 100.0),
                .diffusor_mix         = (float)(plain(Parameter::DiffuseMix) / 100.0),
            },
        .quality =
            {
                .is_on   = plain(Parameter::QualityOn) >= 0.5,
                .rate    = (SoundRate)std::lround(plain(Parameter::QualityRate)),
                .bits    = (std::int32_t)std::lround(plain(Parameter::QualityBits)),
                .is_mono = plain(Parameter::QualityMono) >= 0.5,
            },
        .voice =
            {
                .is_on         = plain(Parameter::VoiceOn) >= 0.5,
                .codec         = (VoiceCodec)std::lround(plain(Parameter::VoiceCodecType)),
                .rate          = (SoundRate)std::lround(plain(Parameter::VoiceRate)),
                .kilobits      = (float)plain(Parameter::VoiceBitrate),
                .speex_bitrate = (std::size_t)std::lround(plain(Parameter::VoiceSpeexBitrate)),
                .packet_loss   = (float)(plain(Parameter::VoicePacketLoss) / 100.0),
            },
        .position = plain(Parameter::PositionRoom) >= 0.5 ? sound_position() : std::optional<SoundPosition>{},
        .order    = effect_order(places),
        .seed     = (std::uint32_t)std::lround(plain(Parameter::Seed)),
    };
}

} // namespace source_dsp
