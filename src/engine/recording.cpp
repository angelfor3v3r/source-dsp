#include "recording.hpp"

#include "engine.hpp"
#include "library.hpp"
#include "source_types.hpp"
#include "utility.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace source_dsp
{

namespace
{

// Gives the decoder an MP3 from memory.
class MemoryStream final : public IAudioStreamEvent
{
public:
    explicit MemoryStream(std::string_view data) noexcept : m_data{data} {}

    std::int32_t StreamRequestData(void *buffer, std::int32_t byte_count, std::int32_t offset) override
    {
        auto rest = m_data.substr(std::min((std::size_t)std::max(offset, 0), m_data.size()));

        return (std::int32_t)rest.copy((char *)buffer, (std::size_t)std::max(byte_count, 0));
    }

private:
    std::string_view m_data{};
};

struct Padding
{
    std::size_t start{};
    std::size_t end{};
};

// MP3s have some silence around the sound, and the encoder writes down how much.
std::optional<Padding> read_padding(std::string_view mp3)
{
    constexpr std::size_t LARGEST_POSITION = 200;
    constexpr std::size_t PADDING_OFFSET   = 21;
    auto                  tag              = mp3.substr(0, LARGEST_POSITION).find("LAME");
    auto                  bytes = tag != std::string_view::npos ? read_value<std::array<std::uint8_t, 3>>(mp3, tag + PADDING_OFFSET) : std::nullopt;
    if (!bytes)
    {
        return {};
    }

    // Two numbers with 12 bits each.
    auto [first, middle, last] = bytes.value();
    auto start                 = (std::size_t)(first << 4 | middle >> 4);
    auto end                   = (std::size_t)((middle & 0xF) << 8 | last);

    // Every MP3 decoder adds this much silence at the start.
    constexpr std::size_t DECODER_DELAY = 529;

    // The encoder's note is in a silent frame of its own at the start.
    constexpr std::size_t FRAME_SIZE = 1152;

    return Padding{.start = FRAME_SIZE + start + DECODER_DELAY, .end = end - std::min(end, DECODER_DELAY)};
}

} // namespace

std::expected<RecordingReader, std::string> RecordingReader::load(const std::filesystem::path &bin_directory)
{
    auto library = Library::load(bin_directory / "vaudio_minimp3.dll");
    if (!library)
    {
        return std::unexpected{std::move(library.error())};
    }

    RecordingReader reader{};
    reader.m_library      = std::move(library.value());
    auto create_interface = (CreateInterfaceFn)reader.m_library.find("CreateInterface");
    auto create           = [&]
    {
        reader.m_audio = create_interface != nullptr ? (IVAudio *)create_interface(VAUDIO_INTERFACE_VERSION, nullptr) : nullptr;

        return reader.m_audio != nullptr;
    };
    if (!run_guarded(create))
    {
        return std::unexpected{"This plugin doesn't know this `vaudio_minimp3.dll`."};
    }

    return reader;
}

std::expected<Recording, std::string> RecordingReader::read(std::string_view file) const
{
    constexpr auto DAMAGED = "A recording of a room is damaged.";

    // The file starts with the size of everything before the sound.
    auto start = read_value<std::uint32_t>(file, 0);
    if (!start || start.value() >= file.size())
    {
        return std::unexpected{DAMAGED};
    }

    auto mp3     = file.substr(start.value());
    auto padding = read_padding(mp3);
    if (!padding)
    {
        return std::unexpected{DAMAGED};
    }

    MemoryStream              stream{mp3};
    std::vector<std::int16_t> samples{};
    auto                      decode = [&]
    {
        // The decoder needs room for more than one frame.
        std::array<std::int16_t, 8192> buffer{};
        auto                          *decoder = m_audio->CreateMP3StreamDecoder(&stream);
        for (auto size = decoder->Decode(buffer.data(), sizeof(buffer)); size > 0; size = decoder->Decode(buffer.data(), sizeof(buffer)))
        {
            samples.append_range(std::span{buffer}.first(std::min((std::size_t)size / sizeof(std::int16_t), buffer.size())));
        }

        bool is_known = decoder->GetOutputChannels() == 2 && decoder->GetOutputRate() == ENGINE_SAMPLE_RATE;
        m_audio->DestroyMP3StreamDecoder(decoder);

        return is_known;
    };

    auto frame_count = [&]() noexcept { return samples.size() / 2; };
    if (!run_guarded(decode) || frame_count() <= padding->start + padding->end)
    {
        return std::unexpected{DAMAGED};
    }

    Recording recording{};
    for (auto i = padding->start; i < frame_count() - padding->end; ++i)
    {
        recording.left.emplace_back((float)samples[i * 2] / SAMPLE_SCALE);
        recording.right.emplace_back((float)samples[i * 2 + 1] / SAMPLE_SCALE);
    }

    return recording;
}

} // namespace source_dsp
