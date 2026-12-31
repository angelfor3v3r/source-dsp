#pragma once

#include "block.hpp"
#include "engine/engine.hpp"
#include "engine/voice_codec.hpp"
#include "low_rates.hpp"
#include "utility.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace source_dsp
{

struct VoiceSettings
{
    bool       is_on{};
    VoiceCodec codec{};

    // Only for CELT. Team Fortress 2 uses 22.05 kHz and 22 kbps.
    SoundRate rate     = SoundRate::Khz22;
    float     kilobits = 22.0f;

    // Only for Speex, from 0 to 4. These are 2.4, 6, 8, 11.2 and 15.2 kbps.
    std::size_t speex_bitrate = 3;

    // From 0 to 1.
    float packet_loss{};
};

// Makes the input sound like the game's voice chat. Each side goes through the codec on its own, so it stays in stereo.
class Voice
{
public:
    // Starts from silence with `settings`, without a fade. This allocates, so never call it on an audio thread.
    Voice(Engine &engine, std::shared_ptr<VoiceCodecs> codecs, const VoiceSettings &settings);

    // The codecs point back into this.
    Voice(const Voice &)             = delete;
    Voice &operator= (const Voice &) = delete;

    // How late the sound is in 44.1 kHz samples. A codec has to collect a whole packet before it can send it.
    static std::size_t delay_frames(const VoiceSettings &settings) noexcept;

    void process(Block &block, const VoiceSettings &settings);

    // Forgets the old sound, and goes on with `settings` without a fade.
    void clear(const VoiceSettings &settings);

    // The seed decides which packets get lost.
    void restart_random(std::uint32_t seed) { m_random.restart(seed); }

private:
    static constexpr std::size_t SPEEX_BITRATE_COUNT = 5;

    // Each of these has its own streams, except for `Off`. The Speex bitrates come last.
    enum Line : std::size_t
    {
        Off = 0,
        Celt11,
        Celt22,
        Speex,
    };

    static constexpr std::size_t LINE_COUNT = Line::Speex + SPEEX_BITRATE_COUNT;

    // Holds sound until there's enough for the next step.
    class Queue
    {
    public:
        explicit Queue(std::size_t silent_frames = 0) noexcept : m_size{silent_frames} {}

        auto size() const noexcept { return m_size; }

        void push(StereoSample frame) noexcept { m_frames[m_size++] = frame; }

        // There have to be enough frames.
        void pop(std::span<StereoSample> frames);

    private:
        std::array<StereoSample, 1024> m_frames{};
        std::size_t                    m_size{};
    };

    // Speex needs 8 kHz, which the engine never uses, so this goes between that and the game's two lower rates.
    class SpeexRate
    {
    public:
        void lower(std::span<StereoSample> khz22, Queue &khz8);

        // A straight line between two samples leaves some of the harshness in, like the engine does when it doubles a rate.
        void raise(std::span<StereoSample> khz8, Queue &khz11) noexcept;

    private:
        static constexpr std::size_t FILTER_TAPS = 48;

        std::array<StereoSample, FILTER_TAPS> m_history{};
        std::int32_t                          m_lower_phase{};
        std::int32_t                          m_raise_phase{};
        StereoSample                          m_previous{};
    };

    // The sound on its way through one line.
    struct Path
    {
        std::size_t line = Line::Off;
        LowRates    rates{};
        SpeexRate   speex_rate{};
        Queue       input{};
        Queue       output{};
    };

    std::size_t find_line(const VoiceSettings &settings) const noexcept;

    // Starts a line over from silence.
    void start(Path &path, std::size_t line);

    void run(Path &path, Block &block, float packet_loss);
    void send_packet(Path &path, std::span<StereoSample> frames, float packet_loss);

    Engine                      &m_engine;
    std::shared_ptr<VoiceCodecs> m_codecs{};
    std::size_t                  m_packet_bytes{};

    std::array<std::array<std::unique_ptr<VoiceStream>, 2>, LINE_COUNT> m_streams{};

    // A new line runs along silently until its sound comes through, and then the old one fades into it.
    Path         m_current{};
    Path         m_next{};
    std::int32_t m_waiting_blocks{};

    Random m_random{};
};

} // namespace source_dsp
