#pragma once

#include "library.hpp"
#include "source_types.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>

namespace source_dsp
{

// The voice chat codecs of the games.
enum class VoiceCodec : std::uint8_t
{
    // From Team Fortress 2 or the Source SDK.
    Celt = 0,

    // From Garry's Mod, which has the only 64-bit version. The older games use it too.
    Speex,
};

// One person talking. Every stream remembers the sound before it, so each channel needs its own.
class VoiceStream
{
public:
    virtual ~VoiceStream() = default;

    // Replaces a packet of sound with what the other players would hear. A lost packet never gets to them.
    virtual void send(std::span<std::int16_t> samples, bool is_lost) = 0;

    // Forgets the old sound.
    virtual void clear() = 0;
};

// Different streams can run on different threads at once.
class VoiceCodecs
{
public:
    // A packet is always this long, about 23 ms for CELT and 20 ms for Speex.
    static constexpr std::size_t CELT_22_FRAMES = 512;
    static constexpr std::size_t CELT_11_FRAMES = 256;
    static constexpr std::size_t SPEEX_FRAMES   = 160;

    // Every plugin in the host shares these. This is slow and allocates the first time, so never call it on an audio thread.
    static std::shared_ptr<VoiceCodecs> shared();

    VoiceCodecs();

    // A codec is missing if its game isn't installed, or if an update broke it.
    bool has(VoiceCodec codec) const noexcept { return state(codec).has_value(); }

    // Why a codec is missing.
    auto &error(VoiceCodec codec) const noexcept { return state(codec).error(); }

    // The codec has to outlive its streams. `byte_count` is the size of a packet, and changing it later changes the bitrate.
    std::unique_ptr<VoiceStream> make_celt(std::size_t packet_frames, const std::size_t &byte_count) const noexcept;

    // `quality` is from 1 to 5.
    std::unique_ptr<VoiceStream> make_speex(std::int32_t quality) const;

private:
    struct Celt
    {
        celt_mode_createFn           mode_create{};
        celt_encoder_create_customFn encoder_create_custom{};
        celt_decoder_create_customFn decoder_create_custom{};
        celt_encoder_init_customFn   encoder_init_custom{};
        celt_decoder_init_customFn   decoder_init_custom{};
        celt_encoder_destroyFn       encoder_destroy{};
        celt_decoder_destroyFn       decoder_destroy{};
        celt_encodeFn                encode{};
        celt_decodeFn                decode{};
    };

    class CeltStream;
    class SpeexStream;

    std::expected<void, std::string> load_celt();
    std::expected<void, std::string> load_speex();

    const std::expected<void, std::string> &state(VoiceCodec codec) const noexcept
    {
        return codec == VoiceCodec::Celt ? m_celt_state : m_speex_state;
    }

    // The modes stay valid until the DLL is unloaded.
    Library           m_celt_library{};
    Library           m_speex_library{};
    Celt              m_celt{};
    const CELTMode   *m_mode_22{};
    const CELTMode   *m_mode_11{};
    CreateInterfaceFn m_create_interface{};

    std::expected<void, std::string> m_celt_state{};
    std::expected<void, std::string> m_speex_state{};
};

} // namespace source_dsp
