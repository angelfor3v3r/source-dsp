#include "voice.hpp"

#include "block.hpp"
#include "engine/engine.hpp"
#include "engine/voice_codec.hpp"
#include "low_rates.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

namespace source_dsp
{

namespace
{

// 22.05 kHz over 8 kHz is 441 over 160, and 8 kHz over 11.025 kHz is 320 over 441.
constexpr std::int32_t LOWER_STEP = 441;
constexpr std::int32_t LOWER_SIZE = 160;
constexpr std::int32_t RAISE_STEP = 320;
constexpr std::int32_t RAISE_SIZE = 441;

// A Speex packet at 11.025 kHz, rounded up. The output never runs dry with this much in front.
constexpr std::size_t SPEEX_QUEUE_FRAMES = 224;

// Measured by comparing the output with the input.
constexpr std::size_t CELT_DELAY_FRAMES  = 733;
constexpr std::size_t SPEEX_DELAY_FRAMES = 1484;

// Longer than the slowest codec, so there's sound to fade to.
constexpr std::int32_t WAITING_BLOCKS = 4;

constexpr std::size_t SMALLEST_PACKET = 4;
constexpr std::size_t LARGEST_PACKET  = 64;

// Lowpasses at 3.6 kHz for every place an 8 kHz sample can land between two 22.05 kHz ones.
template <std::size_t SIZE>
auto make_filters() noexcept
{
    std::array<std::array<float, SIZE>, LOWER_SIZE> filters{};
    for (std::size_t i{}; i < filters.size(); ++i)
    {
        double sum{};
        for (std::size_t j{}; j < SIZE; ++j)
        {
            constexpr auto CUTOFF = 3600.0 / 22050.0;

            auto half      = SIZE / 2.0;
            auto position  = (double)j - (half - 1.0) - (double)i / LOWER_SIZE;
            auto tap       = lowpass_tap(position, CUTOFF, half);
            filters[i][j]  = (float)tap;
            sum           += tap;
        }

        for (auto &&tap : filters[i])
        {
            tap /= (float)sum;
        }
    }

    return filters;
}

auto to_16_bit(std::int32_t sample)
{
    return (std::int16_t)std::clamp(sample, -32768, 32767);
}

} // namespace

Voice::Voice(Engine &engine, std::shared_ptr<VoiceCodecs> codecs, const VoiceSettings &settings) : m_engine{engine}, m_codecs{std::move(codecs)}
{
    for (std::size_t i{}; i < 2; ++i)
    {
        if (m_codecs->has(VoiceCodec::Celt))
        {
            m_streams[Line::Celt11][i] = m_codecs->make_celt(VoiceCodecs::CELT_11_FRAMES, m_packet_bytes);
            m_streams[Line::Celt22][i] = m_codecs->make_celt(VoiceCodecs::CELT_22_FRAMES, m_packet_bytes);
        }

        for (std::size_t j{}; m_codecs->has(VoiceCodec::Speex) && j < SPEEX_BITRATE_COUNT; ++j)
        {
            m_streams[Line::Speex + j][i] = m_codecs->make_speex((std::int32_t)j + 1);
        }
    }

    start(m_current, find_line(settings));
}

std::size_t Voice::delay_frames(const VoiceSettings &settings) noexcept
{
    if (!settings.is_on)
    {
        return 0;
    }

    return settings.codec == VoiceCodec::Celt ? CELT_DELAY_FRAMES : SPEEX_DELAY_FRAMES;
}

std::size_t Voice::find_line(const VoiceSettings &settings) const noexcept
{
    if (!settings.is_on || !m_codecs->has(settings.codec))
    {
        return Line::Off;
    }

    if (settings.codec == VoiceCodec::Speex)
    {
        return Line::Speex + settings.speex_bitrate;
    }

    return settings.rate == SoundRate::Khz11 ? Line::Celt11 : Line::Celt22;
}

void Voice::start(Path &path, std::size_t line)
{
    path      = {};
    path.line = line;
    if (line == Line::Off)
    {
        return;
    }

    // CELT needs two blocks for a packet, so its sound comes out one block later.
    path.output = Queue{line == Line::Celt11 ? LowRates::KHZ11_FRAMES : line == Line::Celt22 ? LowRates::KHZ22_FRAMES : SPEEX_QUEUE_FRAMES};
    for (auto &&stream : m_streams[line])
    {
        stream->clear();
    }
}

void Voice::clear()
{
    start(m_current, m_current.line);
    m_next.line      = Line::Off;
    m_waiting_blocks = 0;
}

void Voice::process(Block &block, const VoiceSettings &settings)
{
    // CELT sends 43 packets a second.
    auto packet_bytes = std::lround(settings.kilobits * 1000.0f / 8.0f * (float)VoiceCodecs::CELT_22_FRAMES / 22050.0f);
    m_packet_bytes    = std::clamp((std::size_t)packet_bytes, SMALLEST_PACKET, LARGEST_PACKET);

    auto line = find_line(settings);
    if (line == m_current.line)
    {
        m_next.line = Line::Off;
        run(m_current, block, settings.packet_loss);

        return;
    }

    // Turning off has nothing to wait for, even if an earlier change left blocks to wait.
    if (line != m_next.line || (line == Line::Off && m_waiting_blocks != 0))
    {
        start(m_next, line);
        m_waiting_blocks = line == Line::Off ? 0 : WAITING_BLOCKS;
    }

    auto next = block;
    run(m_current, block, settings.packet_loss);
    run(m_next, next, settings.packet_loss);
    if (m_waiting_blocks > 0)
    {
        --m_waiting_blocks;

        return;
    }

    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        block[i] = blend(block[i], next[i], block_progress(i));
    }

    m_current   = m_next;
    m_next.line = Line::Off;
}

void Voice::run(Path &path, Block &block, float packet_loss)
{
    if (path.line == Line::Off)
    {
        return;
    }

    std::array<StereoSample, LowRates::KHZ11_FRAMES> khz11{};
    std::array<StereoSample, LowRates::KHZ22_FRAMES> khz22{};
    path.rates.lower(block, khz11, khz22);

    bool is_speex = path.line >= Line::Speex;
    if (is_speex)
    {
        path.speex_rate.lower(khz22, path.input);
    }
    else
    {
        std::span<StereoSample> frames{khz22};
        for (auto &&frame : path.line == Line::Celt11 ? std::span<StereoSample>{khz11} : frames)
        {
            path.input.push(frame);
        }
    }

    std::array<StereoSample, VoiceCodecs::CELT_22_FRAMES> buffer{};
    auto                                                  packet = std::span{buffer}.first(
        is_speex                    ? VoiceCodecs::SPEEX_FRAMES
        : path.line == Line::Celt11 ? VoiceCodecs::CELT_11_FRAMES
                                    : VoiceCodecs::CELT_22_FRAMES
    );
    while (path.input.size() >= packet.size())
    {
        path.input.pop(packet);
        send_packet(path, packet, packet_loss);
        if (is_speex)
        {
            path.speex_rate.raise(packet, path.output);

            continue;
        }

        for (auto &&frame : packet)
        {
            path.output.push(frame);
        }
    }

    auto rate = path.line == Line::Celt22 ? SoundRate::Khz22 : SoundRate::Khz11;
    path.output.pop(std::span{block}.first(rate == SoundRate::Khz22 ? LowRates::KHZ22_FRAMES : LowRates::KHZ11_FRAMES));
    path.rates.raise(m_engine, block, rate);
}

void Voice::send_packet(Path &path, std::span<StereoSample> frames, float packet_loss)
{
    // Both sides lose the same packets, like they would in one call.
    bool is_lost = m_random.next(0.0f, 1.0f) < packet_loss;
    for (auto &&side : {&StereoSample::left, &StereoSample::right})
    {
        std::array<std::int16_t, VoiceCodecs::CELT_22_FRAMES> buffer{};
        std::ranges::transform(frames, buffer.begin(), [side](const StereoSample &frame) { return to_16_bit(frame.*side); });
        m_streams[path.line][side == &StereoSample::left ? 0 : 1]->send(std::span{buffer}.first(frames.size()), is_lost);
        for (std::size_t i{}; i < frames.size(); ++i)
        {
            frames[i].*side = buffer[i];
        }
    }
}

void Voice::Queue::pop(std::span<StereoSample> frames)
{
    std::copy_n(m_frames.begin(), frames.size(), frames.begin());
    std::shift_left(m_frames.begin(), m_frames.begin() + (std::ptrdiff_t)m_size, (std::ptrdiff_t)frames.size());
    m_size -= frames.size();
}

void Voice::SpeexRate::lower(std::span<StereoSample> khz22, Queue &khz8)
{
    static const auto FILTERS = make_filters<FILTER_TAPS>();

    for (auto &&frame : khz22)
    {
        std::ranges::shift_left(m_history, 1);
        m_history.back()  = frame;
        m_lower_phase    -= LOWER_SIZE;
        if (m_lower_phase >= 0)
        {
            continue;
        }

        // The phase says how far the 8 kHz sample is in front of the next one.
        auto  phase  = m_lower_phase + LOWER_SIZE;
        auto &filter = FILTERS[(std::size_t)phase];
        float left{};
        float right{};
        for (std::size_t i{}; i < FILTER_TAPS; ++i)
        {
            left  += (float)m_history[i].left * filter[i];
            right += (float)m_history[i].right * filter[i];
        }

        khz8.push({.left = (std::int32_t)std::lround(left), .right = (std::int32_t)std::lround(right)});
        m_lower_phase += LOWER_STEP;
    }
}

// A straight line between two samples leaves some of the harshness in, like the engine does when it doubles a rate.
void Voice::SpeexRate::raise(std::span<StereoSample> khz8, Queue &khz11) noexcept
{
    for (auto &&frame : khz8)
    {
        for (; m_raise_phase < RAISE_SIZE; m_raise_phase += RAISE_STEP)
        {
            khz11.push(blend(m_previous, frame, (float)m_raise_phase / RAISE_SIZE));
        }

        m_raise_phase -= RAISE_SIZE;
        m_previous     = frame;
    }
}

} // namespace source_dsp
