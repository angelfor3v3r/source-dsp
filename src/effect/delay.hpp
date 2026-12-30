#pragma once

#include "block.hpp"
#include "effect_unit.hpp"
#include "engine/engine.hpp"
#include "fading_slot.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace source_dsp
{

enum class DelayMode : std::uint8_t
{
    Off = 0,
    Standard,
    PingPong,
};

// After `Off`, these are in the order of the engine's own filter types.
enum class DelayFilter : std::uint8_t
{
    Off = 0,
    Lowpass,
    Highpass,
    Bandpass,
};

struct DelaySettings
{
    DelayMode   mode{};
    float       time_milliseconds = 250.0f;
    float       feedback          = 0.5f;
    DelayFilter filter            = DelayFilter::Lowpass;
    float       tone_hertz        = 8000.0f;

    // From -1 at the left to 1 at the right. Ping-pong mirrors it on every echo.
    float pan{};

    float        sample_rate = ENGINE_SAMPLE_RATE;
    std::int32_t bits        = 16;
    float        diffusion{};
    float        chorus{};
    float        drive_decibels{};

    // The input and the echoes are both at full level in the middle, so neither gets quieter until the other is all the way up.
    float mix = 1.0f;
};

// The preset file of the delay's own engine.
constexpr auto DELAY_PRESETS = R"(
{ 0 LINEAR 1 1 0 0 0 0 { 0 0 0 0 } }
{ 1 LINEAR 1 1 0 0 0 0 { FLT LP 8000 0 MED 1 } }
{ 2 LINEAR 1 1 0 0 0 0 { AMP 1 1 1 0 } }
{ 3 LINEAR 1 1 0 0 0 0 { MDY DLINEAR 15 0 1 LP 12000 0 LO 2 0.3 500 1 } }
{ 4 LINEAR 1 1 0 0 0 0 { DFR 1 3 0.7 } }
{ 5 LINEAR 1 1 0 0 0 0 { FLT LP 1000 0 MED 1 } }
{ 6 LINEAR 1 1 0 0 0 0 { DFR 0.5 3 0.7 } }
)";

// The ones in `DELAY_PRESETS` for the rack. The delay changes its own while it runs, so they can't share them.
constexpr std::int32_t RACK_FILTER_PRESET   = 5;
constexpr std::int32_t RACK_DIFFUSOR_PRESET = 6;

// Keeps the time itself, since the engine can't delay for more than a second. Every pass goes through the engine's effects.
class Delay
{
public:
    // `engine` needs `DELAY_PRESETS`. Only share it with the rack's filters and diffusor, since big presets leave no room for these. This allocates,
    // so never call it on an audio thread.
    explicit Delay(Engine &engine);

    // Mixes the echoes into `block`.
    void process(Block &block, const DelaySettings &settings);

    // Forgets the old echoes, for the start of playback.
    void clear();

private:
    // How much of each side goes into each side of the buffer.
    struct Routing
    {
        std::array<std::array<float, 2>, 2> input{};
        std::array<std::array<float, 2>, 2> feedback{};
    };

    static Routing route(const DelaySettings &settings) noexcept;

    void forget();
    void update_filter(const DelaySettings &settings, bool is_at_start);

    // Holds samples and rounds them. The input is already 16-bit at the engine's sample rate, so the highest settings change nothing.
    void reduce(Block &block, const DelaySettings &settings) noexcept;

    StereoSample read(std::size_t delay, std::size_t offset) const noexcept;

    Engine                   &m_engine;
    FadingSlot                m_filter_slot;
    FadingSlot                m_safe_filter_slot;
    EffectUnit                m_drive;
    EffectUnit                m_chorus;
    EffectUnit                m_diffusor;
    std::vector<StereoSample> m_line{};
    std::size_t               m_position{};
    std::size_t               m_filled{};

    std::size_t  m_delay{};
    std::size_t  m_previous_delay{};
    std::int32_t m_time_fade_blocks{};

    DelayFilter m_filter{};
    float       m_tone_hertz{};
    SlotLevels  m_safe_levels{};

    StereoSample m_held{};
    float        m_hold_progress{};

    Routing m_routing{};
    float   m_direct_gain = 1.0f;
    float   m_echo_gain{};
    bool    m_is_at_start = true;
};

} // namespace source_dsp
