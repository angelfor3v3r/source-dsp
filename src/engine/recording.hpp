#pragma once

#include "library.hpp"
#include "source_types.hpp"

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace source_dsp
{

// How a real room sounds, for the games' convolution reverb. Both sides have the same length.
struct Recording
{
    std::vector<float> left{};
    std::vector<float> right{};
};

// Reads Source 2's `.vsnd_c` files with the MP3 decoder next to the Source engine.
class RecordingReader
{
public:
    // `bin_directory` holds the game's `vaudio_minimp3.dll`.
    [[nodiscard]] static std::expected<RecordingReader, std::string> load(const std::filesystem::path &bin_directory);

    // Only for stereo MP3s at 44100 Hz, which is what the games' recordings of rooms are.
    [[nodiscard]] std::expected<Recording, std::string> read(std::string_view file) const;

private:
    RecordingReader() = default;

    Library  m_library{};
    IVAudio *m_audio{};
};

} // namespace source_dsp
