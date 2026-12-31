#include "voice_codec.hpp"

#include "library.hpp"
#include "source_types.hpp"
#include "steam.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace source_dsp
{

namespace
{

constexpr auto SPEEX_NAME = "vaudio_speex";

// Bigger than any packet here.
constexpr std::size_t PACKET_BYTES = 256;

auto explain(GameError &error, std::string_view game) noexcept
{
    return error.is_missing ? std::format("This voice codec needs {}.", game) : std::move(error.message);
}

// Sends a tone through a new stream. A codec that doesn't give it back is broken.
bool try_stream(VoiceStream &stream, std::size_t packet_frames)
{
    constexpr std::size_t PACKET_COUNT = 8;
    constexpr auto        AMPLITUDE    = 8000.0;
    double                energy{};
    for (std::size_t i{}; i < PACKET_COUNT; ++i)
    {
        std::array<std::int16_t, VoiceCodecs::CELT_22_FRAMES> samples{};
        for (std::size_t j{}; j < packet_frames; ++j)
        {
            samples[j] = (std::int16_t)(AMPLITUDE * std::sin(2.0 * std::numbers::pi * 0.05 * (double)(i * packet_frames + j)));
        }

        stream.send(std::span{samples}.first(packet_frames), false);

        // The first packets are still quiet.
        for (std::size_t j{}; i >= PACKET_COUNT / 2 && j < packet_frames; ++j)
        {
            energy += (double)samples[j] * samples[j];
        }
    }

    auto level = std::sqrt(energy / ((double)(packet_frames * PACKET_COUNT) / 2.0)) / (AMPLITUDE / std::numbers::sqrt2);

    return level > 0.5 && level < 2.0;
}

} // namespace

class VoiceCodecs::CeltStream final : public VoiceStream
{
public:
    CeltStream(const Celt &celt, CELTMode *mode, const std::size_t &byte_count) :
        m_celt{celt}, m_mode{mode}, m_byte_count{byte_count}, m_encoder{celt.encoder_create_custom(mode, 1, nullptr)},
        m_decoder{celt.decoder_create_custom(mode, 1, nullptr)}
    {}

    ~CeltStream() override
    {
        m_celt.encoder_destroy(m_encoder);
        m_celt.decoder_destroy(m_decoder);
    }

    CeltStream(const CeltStream &)             = delete;
    CeltStream &operator= (const CeltStream &) = delete;

    void send(std::span<std::int16_t> samples, bool is_lost) override
    {
        std::array<std::uint8_t, PACKET_BYTES> packet{};
        auto                                   frame_count = (std::int32_t)samples.size();
        auto byte_count = m_celt.encode(m_encoder, samples.data(), frame_count, packet.data(), (std::int32_t)std::min(m_byte_count, packet.size()));

        // The codec makes up something to fill the gap when there's no packet.
        bool is_missing = is_lost || byte_count <= 0;
        if (m_celt.decode(m_decoder, is_missing ? nullptr : packet.data(), is_missing ? 0 : byte_count, samples.data(), frame_count) < 0)
        {
            std::ranges::fill(samples, (std::int16_t)0);
        }
    }

    void clear() override
    {
        m_celt.encoder_init_custom(m_encoder, m_mode, 1, nullptr);
        m_celt.decoder_init_custom(m_decoder, m_mode, 1, nullptr);
    }

private:
    const Celt        &m_celt;
    CELTMode          *m_mode{};
    const std::size_t &m_byte_count;
    CELTEncoder       *m_encoder{};
    CELTDecoder       *m_decoder{};
};

class VoiceCodecs::SpeexStream final : public VoiceStream
{
public:
    SpeexStream(CreateInterfaceFn create_interface, IVoiceCodec *codec, std::int32_t quality) :
        m_create_interface{create_interface}, m_codec{codec}, m_quality{quality}
    {
        m_codec->initialize(m_quality);
    }

    // The DLL allocated it, so the DLL has to delete it too.
    ~SpeexStream() override { m_codec->release(); }

    SpeexStream(const SpeexStream &)             = delete;
    SpeexStream &operator= (const SpeexStream &) = delete;

    void send(std::span<std::int16_t> samples, bool is_lost) override
    {
        std::array<char, PACKET_BYTES> packet{};
        auto byte_count = m_codec->compress((char *)samples.data(), (std::int32_t)samples.size(), packet.data(), packet.size(), false);

        // The game's version can't fill gaps like CELT does, so a lost packet is silent.
        std::ranges::fill(samples, (std::int16_t)0);
        if (!is_lost && byte_count > 0)
        {
            m_codec->decompress(packet.data(), byte_count, (char *)samples.data(), (std::int32_t)samples.size_bytes());
        }
    }

    void clear() override
    {
        // `reset` keeps some of the old sound, so this needs a new one.
        auto *codec = (IVoiceCodec *)m_create_interface(SPEEX_NAME, nullptr);
        if (codec == nullptr)
        {
            m_codec->reset();

            return;
        }

        m_codec->release();
        m_codec = codec;
        m_codec->initialize(m_quality);
    }

private:
    CreateInterfaceFn m_create_interface{};
    IVoiceCodec      *m_codec{};
    std::int32_t      m_quality{};
};

std::shared_ptr<VoiceCodecs> VoiceCodecs::shared()
{
    static std::mutex                 mutex{};
    static std::weak_ptr<VoiceCodecs> current{};

    std::scoped_lock lock{mutex};
    auto             codecs = current.lock();
    if (codecs == nullptr)
    {
        codecs  = std::make_shared<VoiceCodecs>();
        current = codecs;
    }

    return codecs;
}

VoiceCodecs::VoiceCodecs() : m_celt_state{load_celt()}, m_speex_state{load_speex()} {}

std::unique_ptr<VoiceStream> VoiceCodecs::make_celt(std::size_t packet_frames, const std::size_t &byte_count) const noexcept
{
    return std::make_unique<CeltStream>(m_celt, packet_frames == CELT_22_FRAMES ? m_mode_22 : m_mode_11, byte_count);
}

std::unique_ptr<VoiceStream> VoiceCodecs::make_speex(std::int32_t quality) const
{
    auto *codec = (IVoiceCodec *)m_create_interface(SPEEX_NAME, nullptr);

    return codec != nullptr ? std::make_unique<SpeexStream>(m_create_interface, codec, quality) : nullptr;
}

std::expected<void, std::string> VoiceCodecs::load_celt()
{
    auto directory = find_engine_directory();
    if (!directory)
    {
        return std::unexpected{explain(directory.error(), "Source SDK Base 2013 Multiplayer")};
    }

    auto library = Library::load(directory.value() / "vaudio_celt.dll");
    if (!library)
    {
        return std::unexpected{std::move(library.error())};
    }

    m_celt_library   = std::move(library.value());
    bool is_complete = true;
    auto find        = [&]<class Function>(Function &function, const char *name) noexcept
    {
        function    = (Function)m_celt_library.find(name);
        is_complete = is_complete && function != nullptr;
    };

    find(m_celt.mode_create, "celt_mode_create");
    find(m_celt.encoder_create_custom, "celt_encoder_create_custom");
    find(m_celt.decoder_create_custom, "celt_decoder_create_custom");
    find(m_celt.encoder_init_custom, "celt_encoder_init_custom");
    find(m_celt.decoder_init_custom, "celt_decoder_init_custom");
    find(m_celt.encoder_destroy, "celt_encoder_destroy");
    find(m_celt.decoder_destroy, "celt_decoder_destroy");
    find(m_celt.encode, "celt_encode");
    find(m_celt.decode, "celt_decode");

    if (!is_complete)
    {
        return std::unexpected{"This plugin doesn't know this `vaudio_celt.dll`."};
    }

    auto test = [this]
    {
        m_mode_22 = m_celt.mode_create(22050, CELT_22_FRAMES, nullptr);
        m_mode_11 = m_celt.mode_create(11025, CELT_11_FRAMES, nullptr);

        std::size_t byte_count = 64;

        return m_mode_22 != nullptr
            && m_mode_11 != nullptr
            && try_stream(*make_celt(CELT_22_FRAMES, byte_count), CELT_22_FRAMES)
            && try_stream(*make_celt(CELT_11_FRAMES, byte_count), CELT_11_FRAMES);
    };
    if (!run_guarded(test))
    {
        return std::unexpected{"The voice codec in `vaudio_celt.dll` doesn't work."};
    }

    return {};
}

std::expected<void, std::string> VoiceCodecs::load_speex()
{
    auto game = find_steam_app(GARRYS_MOD_APP_ID);
    if (!game)
    {
        return std::unexpected{explain(game.error(), "Garry's Mod")};
    }

    auto library = Library::load(game.value() / "bin" / "win64" / "vaudio_speex.dll");
    if (!library)
    {
        return std::unexpected{std::move(library.error())};
    }

    m_speex_library    = std::move(library.value());
    m_create_interface = (CreateInterfaceFn)m_speex_library.find("CreateInterface");
    if (m_create_interface == nullptr)
    {
        return std::unexpected{"This plugin doesn't know this `vaudio_speex.dll`."};
    }

    auto test = [this]
    {
        return std::ranges::all_of(
            std::array{1, 5},
            [this](std::int32_t quality)
            {
                auto stream = make_speex(quality);

                return stream != nullptr && try_stream(*stream, SPEEX_FRAMES);
            }
        );
    };
    if (!run_guarded(test))
    {
        return std::unexpected{"The voice codec in `vaudio_speex.dll` doesn't work."};
    }

    return {};
}

} // namespace source_dsp
