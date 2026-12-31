#include "effect.hpp"

#include "block.hpp"
#include "catalog.hpp"
#include "chain_builder.hpp"
#include "delay.hpp"
#include "effect_order.hpp"
#include "engine/engine.hpp"
#include "engine/steam.hpp"
#include "engine/voice_codec.hpp"
#include "fading_chain.hpp"
#include "fading_slot.hpp"
#include "rack.hpp"

#include <CDSPResampler.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace source_dsp
{

namespace
{

// How gently the resamplers cut off, in percent. This keeps everything up to 20 kHz with a third of the default's latency.
constexpr auto RESAMPLER_BAND = 5.0;

// Fades to or from silence over the whole block.
void fade(Block &block, bool is_fading_in, bool is_fading_out) noexcept
{
    if (!is_fading_in && !is_fading_out)
    {
        return;
    }

    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        auto position = block_progress(i);
        block[i]      = amplify(block[i], (is_fading_in ? position : 1.0f) * (is_fading_out ? 1.0f - position : 1.0f));
    }
}

} // namespace

std::expected<std::unique_ptr<Effect>, std::string> Effect::load()
{
    auto catalog = Catalog::shared();
    if (!catalog->error().empty())
    {
        return std::unexpected{catalog->error()};
    }

    auto directory = find_engine_directory();
    if (!directory)
    {
        return std::unexpected{std::move(directory.error().message)};
    }

    auto engine = Engine::load(directory.value(), {catalog->preset_text()});
    if (!engine)
    {
        return std::unexpected{std::move(engine.error())};
    }

    auto rack_engine = Engine::load(directory.value(), {RACK_PRESETS});
    if (!rack_engine)
    {
        return std::unexpected{std::move(rack_engine.error())};
    }

    auto delay_engine = Engine::load(directory.value(), {DELAY_PRESETS});
    if (!delay_engine)
    {
        return std::unexpected{std::move(delay_engine.error())};
    }

    for (auto &&loaded : {engine->get(), rack_engine->get(), delay_engine->get()})
    {
        if (!loaded->knows_slots())
        {
            return std::unexpected{"This plugin doesn't know how this `engine.dll` plays presets."};
        }
    }

    auto effect             = std::make_unique<Effect>(Key{});
    effect->m_catalog       = std::move(catalog);
    effect->m_voice_codecs  = VoiceCodecs::shared();
    effect->m_engine        = std::move(engine.value());
    effect->m_rack_engine   = std::move(rack_engine.value());
    effect->m_delay_engine  = std::move(delay_engine.value());
    effect->m_chain_builder = std::make_unique<ChainBuilder>(*effect->m_catalog, *effect->m_engine, effect->m_history);

    return effect;
}

void Effect::prepare(double sample_rate, const EffectSettings &settings, bool is_offline)
{
    // The silence below runs without the effects, which `run_block` skips while there's no preset slot.
    m_rack.reset();
    m_delay.reset();
    m_preset_slot.reset();
    m_chain.reset();

    for (std::size_t i{}; i < 2; ++i)
    {
        m_input_resamplers[i]  = std::make_unique<r8b::CDSPResampler16>(sample_rate, ENGINE_SAMPLE_RATE, BLOCK_FRAMES, RESAMPLER_BAND);
        m_output_resamplers[i] = std::make_unique<r8b::CDSPResampler16>(ENGINE_SAMPLE_RATE, sample_rate, BLOCK_FRAMES, RESAMPLER_BAND);
        m_output[i].clear();
    }

    // Run silence through one sample at a time to find how far the output can fall behind, after a second for the resamplers to start. The timing
    // takes too long to repeat at odd sample rates, so this stops after what's enough for 384 kHz.
    constexpr std::size_t MAX_FRAMES = BLOCK_FRAMES * 1280;

    auto        rate        = (std::size_t)sample_rate;
    auto        all_frames  = BLOCK_FRAMES * rate / std::gcd(rate, (std::size_t)ENGINE_SAMPLE_RATE);
    auto        frame_count = rate + std::min(all_frames, MAX_FRAMES);
    float       silence{};
    std::size_t largest_gap{};
    m_block_size = 0;
    for (std::size_t i = 1; i <= frame_count; ++i)
    {
        push({&silence, &silence}, 1);
        largest_gap = std::max(largest_gap, i - std::min(i, m_output[0].size()));
    }

    // The ways that weren't covered only differ by a fraction of a sample at each of the two resamplers.
    if (all_frames > MAX_FRAMES)
    {
        largest_gap += 2;
    }

    m_latency     = (std::int32_t)largest_gap;
    m_sample_rate = sample_rate;
    m_block_size  = 0;

    for (std::size_t i{}; i < 2; ++i)
    {
        m_input_resamplers[i]->clear();
        m_output_resamplers[i]->clear();
        m_output[i].assign(largest_gap, 0.0f);
        m_output[i].reserve((std::size_t)sample_rate);
    }

    m_settings   = settings;
    m_order      = settings.order;
    m_fades_in   = {};
    m_last_dry   = {};
    m_is_offline = is_offline;

    m_voice.emplace(*m_rack_engine, m_voice_codecs, settings.voice);
    restart_random();

    write_preset();
    m_preset_slot.emplace(*m_engine, engine_preset(), FadingSlot::TAIL_REPLAY_BLOCKS);

    restart_chain(true);
    m_room_level = room_level();

    m_delay.emplace(*m_delay_engine);
    m_rack.emplace(*m_rack_engine, *m_delay_engine);
    m_quality.emplace(*m_rack_engine, settings.quality);
}

void Effect::clear()
{
    for (std::size_t i{}; i < 2; ++i)
    {
        m_input_resamplers[i]->clear();
        m_output_resamplers[i]->clear();
        m_output[i].assign((std::size_t)m_latency, 0.0f);
    }

    m_block_size = 0;
    m_order      = m_settings.order;
    m_fades_in   = {};
    m_last_dry   = {};
    restart_random();

    write_preset();
    m_preset_slot->reset(engine_preset(), {}, false);

    restart_chain(m_is_offline);
    m_room_level = room_level();

    m_delay->clear();
    m_rack->clear();
    m_quality.emplace(*m_rack_engine, m_settings.quality);
    m_voice->clear(m_settings.voice);
}

std::int32_t Effect::to_host_samples(std::size_t frame_count) const noexcept
{
    return (std::int32_t)std::lround((double)frame_count * m_sample_rate / ENGINE_SAMPLE_RATE);
}

void Effect::process(ConstChannelPointers input, ChannelPointers output, std::size_t frame_count)
{
    while (frame_count > 0)
    {
        auto count = std::min(frame_count, BLOCK_FRAMES);
        push(input, count);
        for (std::size_t i{}; i < 2; ++i)
        {
            auto end = m_output[i].begin() + (std::ptrdiff_t)count;
            std::copy(m_output[i].begin(), end, output[i]);
            m_output[i].erase(m_output[i].begin(), end);
            input[i]  += count;
            output[i] += count;
        }

        frame_count -= count;
    }
}

void Effect::push(ConstChannelPointers input, std::size_t frame_count)
{
    std::array<double *, 2> resampled{};
    int                     resampled_count{};
    for (std::size_t i{}; i < 2; ++i)
    {
        // Another plugin can send broken numbers, and those would stay in the resamplers and echoes.
        std::transform(input[i], input[i] + frame_count, m_scratch[i].begin(), [](float sample) { return std::isfinite(sample) ? sample : 0.0f; });
        resampled_count = m_input_resamplers[i]->process(m_scratch[i].data(), (int)frame_count, resampled[i]);
    }

    auto to_sample = [](double value)
    {
        // Far louder than any real sound, but it still fits.
        constexpr auto LIMIT = 1e9;

        // Cutting the fraction off instead would lose the quietest sounds.
        return (std::int32_t)std::lround(std::clamp(value * SAMPLE_SCALE, -LIMIT, LIMIT));
    };

    for (int i{}; i < resampled_count; ++i)
    {
        m_block[m_block_size] = {.left = to_sample(resampled[0][i]), .right = to_sample(resampled[1][i])};
        ++m_block_size;
        if (m_block_size == BLOCK_FRAMES)
        {
            run_block();
            m_block_size = 0;
        }
    }

    // With a small buffer, most calls only fill up the block. Playing some of the old input in those leaves less work for the one that runs it.
    if (m_preset_slot)
    {
        m_preset_slot->replay(m_block_size);
    }
}

Effect::Changes Effect::changes_between(const EffectOrder &before, const EffectOrder &after)
{
    // What each step gets its sound from. The first one gets the input, and the last one goes to the output.
    auto find_sources = [](const EffectOrder &order) noexcept
    {
        std::array<std::size_t, EFFECT_STEP_COUNT + 1> sources{};
        auto                                           source = EFFECT_STEP_COUNT;
        for (auto &&step : order)
        {
            sources[(std::size_t)step] = source;
            source                     = (std::size_t)step;
        }

        sources.back() = source;

        return sources;
    };

    Changes changes{};
    std::ranges::transform(find_sources(before), find_sources(after), changes.begin(), std::ranges::not_equal_to{});

    return changes;
}

void Effect::run_effects()
{
    auto next      = m_settings.order;
    auto fades_out = changes_between(m_order, next);
    for (auto &&step : m_order)
    {
        fade(m_block, m_fades_in[(std::size_t)step], fades_out[(std::size_t)step]);
        run_step(step);
    }

    fade(m_block, m_fades_in.back(), fades_out.back());
    m_order    = next;
    m_fades_in = fades_out;
}

void Effect::run_step(EffectStep step)
{
    switch (step)
    {
    case EffectStep::Quality:
    {
        m_quality->process(m_block, m_settings.quality);

        break;
    }

    case EffectStep::Voice:
    {
        m_voice->process(m_block, m_settings.voice);

        break;
    }

    case EffectStep::Preset:
    {
        process_preset();

        break;
    }

    case EffectStep::Delay:
    {
        m_delay->process(m_block, m_settings.delay);

        break;
    }

    default:
    {
        m_rack->process(step, m_block, m_settings.rack);

        break;
    }
    }
}

void Effect::process_preset()
{
    auto preset     = engine_preset();
    bool is_changed = preset != m_preset_slot->preset() || (preset != 0 && preset_values() != m_preset_values);

    update_chain();
    m_history.push(m_block);

    // If a chain is next, the old preset plays until that has faded in.
    auto chain_preset = chain_settings().preset;
    bool is_waiting   = chain_preset != 0 && (chain_preset != m_playing.preset || m_chain->is_fading());
    if (is_changed && !is_waiting && !m_preset_slot->is_fading())
    {
        std::optional<ProcessorOrder> sources{};
        if (preset != 0 && preset == m_preset_slot->preset())
        {
            // An effect that moved is the same one as before.
            auto &old_order = m_preset_values.order;
            std::ranges::transform(
                preset_values().order,
                sources.emplace().begin(),
                [&](std::uint8_t place) { return (std::uint8_t)(std::ranges::find(old_order, place) - old_order.begin()); }
            );
        }

        write_preset();
        m_preset_slot->start(preset, {}, sources);
    }

    auto input   = m_block;
    auto dry     = m_block;
    bool is_late = preset_delay() > 0;
    if (is_late || m_is_dry_late)
    {
        for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
        {
            auto &late = i < m_last_dry.size() ? m_last_dry[i] : input[i - m_last_dry.size()];
            dry[i]     = blend(m_is_dry_late ? late : input[i], is_late ? late : input[i], block_progress(i));
        }
    }

    m_is_dry_late = is_late;
    std::ranges::copy(std::span{input}.last(m_last_dry.size()), m_last_dry.begin());

    m_preset_slot->process(m_block);
    m_chain->process(m_block, input);

    auto level = room_level();
    if (level != 1.0f || m_room_level != 1.0f)
    {
        for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
        {
            auto amount      = std::lerp(m_room_level, level, block_progress(i));
            m_block[i].left  = (std::int32_t)std::lerp((float)dry[i].left, (float)m_block[i].left, amount);
            m_block[i].right = (std::int32_t)std::lerp((float)dry[i].right, (float)m_block[i].right, amount);
        }
    }

    m_room_level = level;
}

const PresetValues &Effect::preset_values() const
{
    return m_settings.preset_values ? m_settings.preset_values.value() : (*m_catalog)[m_settings.preset].effects.values;
}

std::int32_t Effect::engine_preset() const
{
    auto &preset = (*m_catalog)[m_settings.preset];

    return preset.effects.with(preset_values()).is_empty() ? 0 : preset.engine_preset;
}

ChainSettings Effect::chain_settings() const
{
    auto &preset      = (*m_catalog)[m_settings.preset];
    bool  is_in_chain = preset.is_room || preset.mix != nullptr;
    if (!is_in_chain || preset.effects.with(preset_values()).is_empty())
    {
        return {.seed = m_seed};
    }

    return {.preset = m_settings.preset, .values = preset_values(), .seed = m_seed};
}

void Effect::restart_chain(bool can_wait)
{
    // The old one has to go first, since it could be using one of the helpers for rooms.
    m_chain.reset();
    m_history.clear();

    auto settings = chain_settings();
    if (settings.preset != 0 && can_wait)
    {
        m_chain_builder->wait_for(settings, ChainStart::Silence);
    }

    // If it isn't there yet, `update_chain` fades it in later.
    bool is_ready = settings.preset != 0 && m_chain_builder->prepare(settings, ChainStart::Silence);
    m_chain.emplace(is_ready ? m_chain_builder->take() : nullptr);
    m_playing = is_ready ? settings : ChainSettings{.seed = m_seed};

    m_is_dry_late = preset_delay() > 0;
}

void Effect::update_chain()
{
    if (m_chain->is_fading())
    {
        return;
    }

    if (m_chain->is_broken())
    {
        // The helper crashed, so the sound only goes through. Let go of it, so another one can start.
        m_chain->start(nullptr);
        m_playing = {.seed = m_seed};

        return;
    }

    auto settings  = chain_settings();
    bool is_change = settings != m_playing;
    if (settings.preset == 0)
    {
        // If the engine plays the next preset, keep the old chain until that has faded in.
        bool is_waiting = m_preset_slot->preset() != engine_preset() || m_preset_slot->is_fading();
        if (is_change && !is_waiting)
        {
            m_chain->start(nullptr);
            m_playing = settings;
        }

        return;
    }

    if (is_change && m_is_offline)
    {
        m_chain_builder->wait_for(settings, ChainStart::OldInput);
    }

    // While a knob moves, every chain is a bit out of date once it's ready. Play it anyway, or the sound wouldn't change until the knob stops.
    auto *ready    = m_chain_builder->ready_settings();
    bool  is_newer = ready != nullptr && ready->preset == settings.preset && *ready != m_playing;
    if (!is_change || !is_newer)
    {
        // Keep the old sound until the new chain is ready. Without a change, this keeps one ready for `clear`.
        m_chain_builder->prepare(settings, is_change ? ChainStart::OldInput : ChainStart::Silence);

        return;
    }

    m_playing = *ready;
    m_chain->start(m_chain_builder->take());
}

void Effect::write_preset()
{
    m_preset_values = preset_values();
    auto preset     = engine_preset();
    if (preset != 0)
    {
        m_engine->write_preset(preset, (*m_catalog)[m_settings.preset].effects.with(m_preset_values));
    }
}

float Effect::room_level() const
{
    return m_settings.position ? m_engine->room_level((*m_catalog)[m_settings.preset].engine_preset, m_settings.position.value()) : 1.0f;
}

void Effect::restart_random()
{
    m_seed = m_settings.seed;
    m_engine->restart_random(m_seed);
    m_delay_engine->restart_random(m_seed);
    m_rack_engine->restart_random(m_seed);
    m_voice->restart_random(m_seed);
    m_playing.seed = m_seed;

    if (m_chain)
    {
        m_chain->restart_random(m_seed);
    }
}

void Effect::run_block()
{
    if (m_preset_slot)
    {
        if (m_seed != m_settings.seed)
        {
            restart_random();
        }

        run_effects();
    }

    std::array<std::array<double, BLOCK_FRAMES>, 2> samples{};
    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        samples[0][i] = (float)m_block[i].left / SAMPLE_SCALE;
        samples[1][i] = (float)m_block[i].right / SAMPLE_SCALE;
    }

    for (std::size_t i{}; i < 2; ++i)
    {
        double *resampled{};
        int     count = m_output_resamplers[i]->process(samples[i].data(), BLOCK_FRAMES, resampled);
        m_output[i].insert(m_output[i].end(), resampled, resampled + count);
    }
}

} // namespace source_dsp
