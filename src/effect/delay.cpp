#include "delay.hpp"

#include "block.hpp"
#include "effect_unit.hpp"
#include "engine/engine.hpp"
#include "fading_slot.hpp"
#include "filter.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <utility>

namespace source_dsp
{

namespace
{

// About 11 seconds, enough for 16 steps at 22 BPM.
constexpr std::size_t LINE_FRAMES = BLOCK_FRAMES * 1000;

constexpr std::int32_t FILTER_PRESET = 1;

// How late these make the sound at the highest setting, on average. Without taking this off the time, the echoes would drift off the beat.
constexpr auto CHORUS_MILLISECONDS   = 5.2f;
constexpr auto DIFFUSOR_MILLISECONDS = 60.0f;

// The most of an echo that can go into the next one.
constexpr auto LOOP_GAIN_LIMIT = 0.95f;

// How much the chorus and the diffusor can turn an echo up to keep its level.
auto loop_mix_gain(const DelaySettings &settings) noexcept
{
    return mix_gain(MixMode::KeepLevel, settings.chorus * CHORUS_FULL_MIX) * mix_gain(MixMode::KeepLevel, settings.diffusion);
}

} // namespace

Delay::Delay(Engine &engine) :
    m_engine{engine}, m_filter_slot{engine, 0}, m_safe_filter_slot{engine, 0}, m_drive{engine, 2}, m_chorus{engine, 3, MixMode::KeepLevel},
    // Each echo goes through this again to make the next one. `MixMode::Diffusor` turns them up too much for that, so they'd fade too slowly.
    m_diffusor{engine, 4, MixMode::KeepLevel, DIFFUSOR_REPLAY_BLOCKS}, m_line(LINE_FRAMES)
{}

void Delay::clear()
{
    forget();
    m_is_at_start = true;
}

void Delay::forget()
{
    if (m_filled == 0)
    {
        return;
    }

    m_filled        = 0;
    m_held          = {};
    m_hold_progress = 0.0f;
    m_drive.clear();
    m_chorus.clear();
    m_diffusor.clear();
}

void Delay::process(Block &block, const DelaySettings &settings)
{
    bool is_on         = settings.mode != DelayMode::Off;
    auto direct_target = is_on ? std::min((1.0f - settings.mix) * 2.0f, 1.0f) : 1.0f;
    auto echo_target   = is_on ? std::min(settings.mix * 2.0f, 1.0f) : 0.0f;
    bool is_at_start   = std::exchange(m_is_at_start, false);
    if (is_at_start)
    {
        m_direct_gain = direct_target;
        m_echo_gain   = echo_target;
    }

    if (!is_on && m_echo_gain == 0.0f)
    {
        // Otherwise, the old echoes are heard when the delay is turned back on.
        forget();

        return;
    }

    auto milliseconds = settings.time_milliseconds - settings.chorus * CHORUS_MILLISECONDS - settings.diffusion * DIFFUSOR_MILLISECONDS;
    auto delay        = (std::size_t)std::lround(std::max(milliseconds, 0.0f) * ENGINE_SAMPLE_RATE / 1000.0f);

    // A whole block is read before it's written, so the delay can't be shorter than that.
    delay = std::clamp(delay, BLOCK_FRAMES, LINE_FRAMES);

    auto target = route(settings);
    if (m_filled == 0)
    {
        m_delay            = delay;
        m_time_fade_blocks = 0;
        m_routing          = target;
    }
    else if (m_time_fade_blocks == 0 && m_delay != delay)
    {
        m_previous_delay   = m_delay;
        m_delay            = delay;
        m_time_fade_blocks = FADE_BLOCKS;
    }

    update_filter(settings, is_at_start);

    Block echoes{};
    Block loop{};
    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        auto echo = read(m_delay, i);
        if (m_time_fade_blocks > 0)
        {
            auto previous = read(m_previous_delay, i);
            auto progress = ((float)(FADE_BLOCKS - m_time_fade_blocks) * BLOCK_FRAMES + (float)i) / (FADE_BLOCKS * BLOCK_FRAMES);
            echo          = blend(previous, echo, progress);
        }

        auto progress = block_progress(i);
        auto mix      = [&](std::size_t side) noexcept
        {
            auto gain = [&](auto &&from, auto &&to, std::size_t source) noexcept
            { return std::lerp(from[side][source], to[side][source], progress); };

            return (std::int32_t)((float)block[i].left * gain(m_routing.input, target.input, 0)
                                  + (float)block[i].right * gain(m_routing.input, target.input, 1)
                                  + (float)echo.left * gain(m_routing.feedback, target.feedback, 0)
                                  + (float)echo.right * gain(m_routing.feedback, target.feedback, 1));
        };

        loop[i]   = {.left = mix(0), .right = mix(1)};
        echoes[i] = echo;
    }

    auto safe = loop;
    m_filter_slot.process(loop);
    m_safe_filter_slot.process(safe);
    replace_overflows(loop, safe, m_safe_levels);

    m_drive.process(loop, drive_values(settings.drive_decibels), settings.drive_decibels > 0.0f ? 1.0f : 0.0f);
    m_chorus.process(loop, {}, settings.chorus * CHORUS_FULL_MIX);
    m_diffusor.process(loop, {}, settings.diffusion);
    reduce(loop, settings);
    std::ranges::copy(loop, m_line.begin() + (std::ptrdiff_t)m_position);
    m_position = (m_position + BLOCK_FRAMES) % LINE_FRAMES;
    m_filled   = std::min(m_filled + BLOCK_FRAMES, LINE_FRAMES);

    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        auto progress  = block_progress(i);
        auto direct    = std::lerp(m_direct_gain, direct_target, progress);
        auto wet       = std::lerp(m_echo_gain, echo_target, progress);
        block[i].left  = (std::int32_t)((float)block[i].left * direct + (float)echoes[i].left * wet);
        block[i].right = (std::int32_t)((float)block[i].right * direct + (float)echoes[i].right * wet);
    }

    m_direct_gain      = direct_target;
    m_echo_gain        = echo_target;
    m_routing          = target;
    m_time_fade_blocks = std::max(m_time_fade_blocks - 1, 0);
}

Delay::Routing Delay::route(const DelaySettings &settings) noexcept
{
    // Every pass goes through the effects again, so the echoes would grow without taking their gain back off here.
    auto feedback = std::min(settings.feedback, LOOP_GAIN_LIMIT / loop_mix_gain(settings)) / drive_gain(settings.drive_decibels);
    switch (settings.mode)
    {
    case DelayMode::Standard:
    {
        // Moves the other side over instead of only turning it down, so nothing that's only on that side gets lost.
        auto angle = std::abs(settings.pan) * std::numbers::pi_v<float> / 2.0f;
        auto moved = std::sin(angle);

        // Keeps the level of a sound that's the same on both sides.
        auto gain = 1.0f / std::sqrt(1.0f + moved);

        std::size_t side  = settings.pan > 0.0f ? 1 : 0;
        std::size_t other = 1 - side;
        Routing     routing{};
        routing.input[side][side]   = gain;
        routing.input[side][other]  = moved * gain;
        routing.input[other][other] = std::cos(angle) * gain;
        routing.feedback            = {{{feedback, 0.0f}, {0.0f, feedback}}};

        return routing;
    }

    case DelayMode::PingPong:
    {
        // Everything goes in at the pan, then swaps sides on every pass.
        auto angle = (settings.pan + 1.0f) * std::numbers::pi_v<float> / 4.0f;
        auto left  = std::cos(angle) * 0.5f;
        auto right = std::sin(angle) * 0.5f;

        Routing routing{};
        routing.input    = {{{left, left}, {right, right}}};
        routing.feedback = {{{0.0f, feedback}, {feedback, 0.0f}}};

        return routing;
    }

    case DelayMode::Off: break;
    }

    return {};
}

void Delay::update_filter(const DelaySettings &settings, bool is_at_start)
{
    bool is_empty   = m_filled == 0;
    bool is_changed = m_filter != settings.filter || m_tone_hertz != settings.tone_hertz;
    if (!is_empty && (m_filter_slot.is_fading() || !is_changed))
    {
        return;
    }

    m_filter     = settings.filter;
    m_tone_hertz = settings.tone_hertz;

    auto start = [&](FadingSlot &slot, std::int32_t preset, std::optional<SlotLevels> levels = {})
    {
        if (is_empty)
        {
            slot.reset(preset, levels, !is_at_start);
        }
        else
        {
            slot.start(preset, levels);
        }
    };
    if (m_filter == DelayFilter::Off)
    {
        // The levels stay, since the old filter can still overflow while it fades out.
        start(m_filter_slot, 0);
        start(m_safe_filter_slot, 0);

        return;
    }

    auto kind = (FilterKind)((std::int32_t)m_filter - (std::int32_t)DelayFilter::Lowpass);
    for (auto &&[parameter, value] : filter_values(kind, Slope::Db12, m_tone_hertz))
    {
        m_engine.set_parameter(FILTER_PRESET, 0, parameter, value);
    }

    m_safe_levels = filter_levels(kind, m_tone_hertz);
    start(m_filter_slot, FILTER_PRESET);
    start(m_safe_filter_slot, FILTER_PRESET, m_safe_levels);
}

void Delay::reduce(Block &block, const DelaySettings &settings) noexcept
{
    auto hold_step = settings.sample_rate / ENGINE_SAMPLE_RATE;
    for (auto &&frame : block)
    {
        m_hold_progress += hold_step;
        if (m_hold_progress >= 1.0f)
        {
            m_hold_progress -= 1.0f;
            m_held           = round_to_bits(frame, settings.bits);
        }

        frame = m_held;
    }
}

StereoSample Delay::read(std::size_t delay, std::size_t offset) const noexcept
{
    if (delay - offset > m_filled)
    {
        return {};
    }

    return m_line[(m_position + offset + LINE_FRAMES - delay) % LINE_FRAMES];
}

} // namespace source_dsp
