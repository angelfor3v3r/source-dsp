#pragma once

#include "library.hpp"
#include "recording.hpp"
#include "source2_types.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace source_dsp
{

// A number, a switch or the name of a choice.
using GraphValue = std::variant<float, bool, std::string>;

struct GraphEffect
{
    // The class of its settings, such as `CVMixDelayProcessorDesc`.
    std::string class_name{};

    // How much of its output is the effect. The rest is what went in.
    float mix = 1.0f;

    // By name. A setting inside of another one has both names, such as `m_filterType.m_flQ`.
    std::vector<std::pair<std::string, GraphValue>> settings{};

    // Only for convolution reverbs. The graph has the path, and whoever reads it has to load the recording.
    std::string                recording_path{};
    std::shared_ptr<Recording> recording{};
};

enum class MixCommand : std::uint8_t
{
    // Replaces the output with the input.
    Copy = 0,

    // Adds the input to the output.
    Add,

    // Runs an effect.
    Process,

    // Runs an effect that makes its own sound, so it has no input.
    Generate,

    // Lets an effect hear the input, which decides how it changes the sound it gets next.
    Sidechain,
};

// Graphs mix in a few separate buffers. The sound starts in the first one and ends up in the last one.
constexpr std::size_t MIX_BUFFER_COUNT = 4;
constexpr std::size_t MIX_OUTPUT       = MIX_BUFFER_COUNT - 1;

struct MixStep
{
    MixCommand   command{};
    std::uint8_t input{};
    std::uint8_t output{};
    std::uint8_t effect{};

    // Only for `Copy` and `Add`.
    float volume = 1.0f;
};

// A Source 2 mix graph.
struct Graph
{
    std::vector<GraphEffect> effects{};
    std::vector<MixStep>     steps{};

    // Deadlock's interiors only have one.
    std::int32_t channel_count = 2;

    // All of its settings, for telling graphs apart.
    std::string text() const;
};

// Reads Source 2's `.vmix_c` files with the game's own code.
class GraphReader
{
public:
    // `bin_directory` holds the game's `tier0.dll`.
    [[nodiscard]] static std::expected<GraphReader, std::string> load(const std::filesystem::path &bin_directory);

    // Fails if the graph does something that this plugin doesn't know.
    [[nodiscard]] std::expected<Graph, std::string> read(std::string_view file);

    // Returns each effect as a graph of its own, with its name. A game's main mix has some that aren't anywhere else.
    [[nodiscard]] std::expected<std::vector<std::pair<std::string, Graph>>, std::string> read_effects(std::string_view file);

    // Returns the presets that are only in this file, written like in `dsp_presets.txt`. Half-Life: Alyx has some.
    [[nodiscard]] std::expected<std::string, std::string> read_presets(std::string_view file);

private:
    GraphReader() = default;

    std::expected<std::string, std::string> to_json(std::string_view file);

    Library m_library{};

    CUtlBuffer_ConstructorFn m_create_buffer{};
    LoadKV3Fn                m_load{};
    LoadKV3FromJSONFn        m_load_json{};
    SaveKV3AsJSONFn          m_save{};
    CUtlString_PurgeFn       m_free_text{};
};

} // namespace source_dsp
