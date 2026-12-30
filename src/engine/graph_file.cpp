#include "graph_file.hpp"

#include "library.hpp"
#include "source2_types.hpp"
#include "utility.hpp"

#include <public.sdk/source/vst/moduleinfo/jsoncxx.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace std::string_view_literals;

namespace source_dsp
{

namespace
{

constexpr auto DAMAGED = "The file is damaged.";

// Takes what `GraphReader::to_json` returns, and passes its error on.
std::expected<JSON::Document, std::string> parse(std::expected<std::string, std::string> json)
{
    if (!json)
    {
        return std::unexpected{std::move(json.error())};
    }

    auto  parsed   = JSON::Document::parse(json.value());
    auto *document = std::get_if<JSON::Document>(&parsed);
    if (document == nullptr)
    {
        return std::unexpected{DAMAGED};
    }

    return std::move(*document);
}

// Every compiled Source 2 file is a list of blocks. Offsets in it count from where they're written.
std::optional<std::string_view> find_data_block(std::string_view file)
{
    constexpr std::size_t LIST_OFFSET = 8;
    constexpr std::size_t LIST_COUNT  = 12;
    auto                  list        = read_value<std::uint32_t>(file, LIST_OFFSET);
    auto                  count       = read_value<std::uint32_t>(file, LIST_COUNT);
    if (!list || !count)
    {
        return {};
    }

    for (std::size_t i{}; i < count.value(); ++i)
    {
        constexpr std::size_t BLOCK_BYTES = 12;
        auto                  block       = LIST_OFFSET + list.value() + i * BLOCK_BYTES;
        auto                  offset      = read_value<std::uint32_t>(file, block + 4);
        auto                  size        = read_value<std::uint32_t>(file, block + 8);
        if (!offset || !size)
        {
            return {};
        }

        if (file.substr(block, 4) == "DATA")
        {
            auto start = block + 4 + offset.value();
            if (start > file.size() || size.value() > file.size() - start)
            {
                return {};
            }

            return file.substr(start, size.value());
        }
    }

    return {};
}

std::optional<JSON::Value> find(const std::optional<JSON::Value> &value, std::string_view name)
{
    auto object = value ? value->asObject() : std::nullopt;
    if (object)
    {
        for (auto &&element : object.value())
        {
            if (element.name().text() == name)
            {
                return element.value();
            }
        }
    }

    return {};
}

std::optional<double> read_number(const std::optional<JSON::Value> &value)
{
    auto number = value ? value->asNumber() : std::nullopt;
    if (!number)
    {
        return {};
    }

    return number->getDouble();
}

auto read_text(const std::optional<JSON::Value> &value)
{
    auto text = value ? value->asString() : std::nullopt;

    return text ? std::string{text->text()} : std::string{};
}

auto read_list(const std::optional<JSON::Value> &value)
{
    std::vector<JSON::Value> list{};
    auto                     array = value ? value->asArray() : std::nullopt;
    if (array)
    {
        for (auto &&element : array.value())
        {
            list.emplace_back(element.value());
        }
    }

    return list;
}

// Settings inside of others get both names, like `m_filter.m_flQ`. The ones in lists get a number, like `m_stages.0.m_flQ`.
void read_setting(const JSON::Value &value, std::string name, std::vector<std::pair<std::string, GraphValue>> &settings)
{
    auto object = value.asObject();
    if (object)
    {
        for (auto &&element : object.value())
        {
            read_setting(element.value(), std::format("{}.{}", name, element.name().text()), settings);
        }

        return;
    }

    if (value.asArray())
    {
        auto list = read_list(value);
        for (std::size_t i{}; i < list.size(); ++i)
        {
            read_setting(list[i], std::format("{}.{}", name, i), settings);
        }

        return;
    }

    auto number = read_number(value);
    if (number)
    {
        settings.emplace_back(std::move(name), (float)number.value());

        return;
    }

    auto boolean = value.asBoolean();
    if (boolean)
    {
        settings.emplace_back(std::move(name), (bool)boolean.value());

        return;
    }

    settings.emplace_back(std::move(name), read_text(value));
}

// Graphs keep the values that can change while they play in a list of 32-bit words.
class GraphValues
{
public:
    explicit GraphValues(const JSON::Value &graph)
    {
        for (auto &&word : read_list(find(find(graph, "m_heap"), "m_storage")))
        {
            m_words.emplace_back(std::bit_cast<float>((std::uint32_t)read_number(word).value_or(0.0)));
        }
    }

    std::optional<float> read(const std::optional<JSON::Value> &reference) const
    {
        auto index = read_number(find(reference, "index"));
        if (read_text(find(reference, "category")) != "HEAP_OFFSET" || !index || index.value() < 0.0 || index.value() >= (double)m_words.size())
        {
            return {};
        }

        return m_words[(std::size_t)index.value()];
    }

    // Does nothing if either of them isn't in the list.
    void copy(const std::optional<JSON::Value> &from, const std::optional<JSON::Value> &to)
    {
        auto value = read(from);
        if (value && read(to))
        {
            m_words[(std::size_t)read_number(find(to, "index")).value()] = value.value();
        }
    }

private:
    std::vector<float> m_words{};
};

std::optional<std::uint8_t> read_buffer(const std::optional<JSON::Value> &reference)
{
    auto index = read_number(find(reference, "index"));
    if (read_text(find(reference, "category")) != "SUBMIX_INDEX" || !index || index.value() < 0.0 || index.value() >= (double)MIX_OUTPUT)
    {
        return {};
    }

    return (std::uint8_t)index.value();
}

// Returns nothing if a part of it is missing.
std::optional<GraphEffect> read_effect(const JSON::Value &graph, const JSON::Value &processor, const GraphValues &values)
{
    auto mix      = values.read(find(find(processor, "m_paramMix"), "m_offset"));
    auto settings = find(processor, "m_desc");
    auto object   = settings ? settings->asObject() : std::nullopt;
    if (!mix || !object)
    {
        return {};
    }

    GraphEffect effect{.class_name = read_text(find(processor, "_class")), .mix = std::clamp(mix.value(), 0.0f, 1.0f)};
    for (auto &&element : object.value())
    {
        read_setting(element.value(), std::string{element.name().text()}, effect.settings);
    }

    // The recording is one of the graph's inputs.
    auto input  = read_number(find(find(processor, "m_paramImpulseResponse"), "index"));
    auto inputs = read_list(find(graph, "m_inputDefaultValues"));
    if (input && input.value() >= 0.0 && input.value() < (double)inputs.size())
    {
        effect.recording_path = read_text(find(inputs[(std::size_t)input.value()], "m_defaultValue"));
    }

    return effect;
}

std::optional<Graph> read_graph(const JSON::Value &source)
{
    Graph       graph{};
    GraphValues values{source};
    if (read_number(find(source, "m_nGraphOutputChannels")) == 1.0)
    {
        graph.channel_count = 1;
    }

    // Where each of the file's effects is in `graph`. The ones that are off aren't in it.
    std::vector<std::optional<std::uint8_t>> effects{};
    for (auto &&processor : read_list(find(source, "m_Processors")))
    {
        auto enabled = values.read(find(find(processor, "m_paramEnable"), "m_offset"));
        if (enabled == 0.0f)
        {
            effects.emplace_back();

            continue;
        }

        auto effect = read_effect(source, processor, values);
        if (!enabled || !effect)
        {
            return {};
        }

        effects.emplace_back((std::uint8_t)graph.effects.size());
        graph.effects.emplace_back(std::move(effect.value()));
    }

    for (auto &&command : read_list(find(source, "m_MixCommands")))
    {
        auto name   = read_text(find(command, "command"));
        auto target = find(command, "m_nInputValue0");
        if (name == "CMD_CONTROL_COND_COPY_IF_NEGATIVE" && values.read(target).value_or(0.0f) < 0.0f)
        {
            // Volumes below 0 aren't set yet, and this is where they get their normal value.
            values.copy(find(command, "m_nInputValue1"), target);

            continue;
        }

        // These don't change the sound. The other controls only do something when the game changes them.
        if (name == "CMD_SUBMIX_DEBUG" || name.starts_with("CMD_SUBMIX_METER") || name.starts_with("CMD_CONTROL_"))
        {
            continue;
        }

        auto input  = read_buffer(find(command, "inputSubmix0"));
        auto output = read_buffer(find(command, "outputSubmix"));
        if (name == "CMD_SUBMIX_COPY" || name == "CMD_SUBMIX_ACCUMULATE")
        {
            auto volume = values.read(find(command, "m_nInputValue0"));
            if (!input || !output || !volume)
            {
                return {};
            }

            auto mix_command = name == "CMD_SUBMIX_COPY" ? MixCommand::Copy : MixCommand::Add;
            graph.steps.emplace_back(mix_command, input.value(), output.value(), (std::uint8_t)0, volume.value());
        }
        else if (name == "CMD_SUBMIX_OUTPUT" || name == "CMD_SUBMIX_OUTPUTx2")
        {
            auto volume = values.read(find(command, "m_nInputValue0"));
            if (!input || !volume)
            {
                return {};
            }

            graph.steps.emplace_back(MixCommand::Copy, input.value(), (std::uint8_t)MIX_OUTPUT, (std::uint8_t)0, volume.value());
            if (name == "CMD_SUBMIX_OUTPUTx2")
            {
                auto second_input  = read_buffer(find(command, "inputSubmix1"));
                auto second_volume = values.read(find(command, "m_nInputValue1"));
                if (!second_input || !second_volume)
                {
                    return {};
                }

                graph.steps.emplace_back(MixCommand::Add, second_input.value(), (std::uint8_t)MIX_OUTPUT, (std::uint8_t)0, second_volume.value());
            }
        }
        else if (name == "CMD_SUBMIX_PROCESS" || name == "CMD_SUBMIX_GENERATE" || name == "CMD_SUBMIX_GENERATE_SIDECHAIN")
        {
            auto number       = read_number(find(command, "processor"));
            bool is_generator = name == "CMD_SUBMIX_GENERATE";
            if (!output || (!input && !is_generator) || !number || number.value() < 0.0 || number.value() >= (double)effects.size())
            {
                return {};
            }

            auto effect = effects[(std::size_t)number.value()];
            if (effect)
            {
                auto mix_command = is_generator ? MixCommand::Generate : name == "CMD_SUBMIX_PROCESS" ? MixCommand::Process : MixCommand::Sidechain;
                graph.steps.emplace_back(mix_command, input.value_or(0), output.value(), effect.value());
            }
            else if (input && input != output)
            {
                graph.steps.emplace_back(MixCommand::Copy, input.value(), output.value());
            }
        }
        else
        {
            return {};
        }
    }

    return graph;
}

} // namespace

std::string Graph::text() const
{
    std::string result{};
    for (auto &&step : steps)
    {
        result += std::format("{} {} {} {} {} ", (std::int32_t)step.command, step.input, step.output, step.effect, step.volume);
    }

    for (auto &&effect : effects)
    {
        result += std::format("{} {} ", effect.class_name, effect.mix);
        for (auto &&[name, value] : effect.settings)
        {
            result += name + " " + std::visit([](auto &&setting) { return std::format("{} ", setting); }, value);
        }

        if (!effect.recording_path.empty())
        {
            result += effect.recording_path + " ";
        }
    }

    return result;
}

std::expected<GraphReader, std::string> GraphReader::load(const std::filesystem::path &bin_directory)
{
    auto library = Library::load(bin_directory / "tier0.dll");
    if (!library)
    {
        return std::unexpected{std::move(library.error())};
    }

    GraphReader reader{};
    reader.m_library       = std::move(library.value());
    reader.m_create_buffer = (CUtlBuffer_ConstructorFn)reader.m_library.find("??0CUtlBuffer@@QEAA@PEBXHW4BufferFlags_t@0@@Z");
    reader.m_load          = (LoadKV3Fn)reader.m_library.find("?LoadKV3@@YA_NPEAVKeyValues3@@PEAVCUtlString@@PEAVCUtlBuffer@@AEBUKV3ID_t@@PEBDI@Z");
    reader.m_load_json     = (LoadKV3FromJSONFn)reader.m_library.find("?LoadKV3FromJSON@@YA_NPEAVKeyValues3@@PEAVCUtlString@@PEBD2I@Z");
    reader.m_save          = (SaveKV3AsJSONFn)reader.m_library.find("?SaveKV3AsJSON@@YA_NPEBVKeyValues3@@PEAVCUtlString@@1@Z");
    reader.m_free_text     = (CUtlString_PurgeFn)reader.m_library.find("?Purge@CUtlString@@QEAAXXZ");
    if (reader.m_create_buffer == nullptr
        || reader.m_load == nullptr
        || reader.m_load_json == nullptr
        || reader.m_save == nullptr
        || reader.m_free_text == nullptr)
    {
        return std::unexpected{"This plugin doesn't know this version of `tier0.dll`."};
    }

    return reader;
}

std::expected<std::string, std::string> GraphReader::to_json(std::string_view file)
{
    auto data = find_data_block(file);
    if (!data)
    {
        return std::unexpected{DAMAGED};
    }

    // Room for the game's own objects. A 1 in the first byte is an empty value.
    alignas(16) std::array<std::byte, 1024> buffer{};
    alignas(16) std::array<std::byte, 64>   values{(std::byte)1};
    CUtlString                              error{};
    CUtlString                              text{};
    auto                                    convert = [&]
    {
        constexpr std::int32_t READ_ONLY = 8;
        constexpr KV3ID_t      GENERIC_FORMAT{.name = "generic", .low = 0x469806E97412167C, .high = 0xE73790B53EE6F2AF};
        auto                  *input  = (CUtlBuffer *)buffer.data();
        auto                  *output = (KeyValues3 *)values.data();
        m_create_buffer(input, data->data(), (std::int32_t)data->size(), READ_ONLY);

        bool is_converted = m_load(output, &error, input, GENERIC_FORMAT, "", 0) && m_save(output, &error, &text) && text.m_pString != nullptr;

        // The game has no function that only frees the values, but loading something else over them does.
        m_load_json(output, &error, "null", "", 0);
        m_free_text(&error);

        return is_converted;
    };
    if (!run_guarded(convert))
    {
        return std::unexpected{DAMAGED};
    }

    std::string json = text.m_pString;
    m_free_text(&text);

    // Lists have one value on each line. The game writes `nan` for some, but JSON doesn't have that.
    constexpr std::string_view NOT_A_NUMBER = "\tnan";
    for (auto place = json.find(NOT_A_NUMBER); place != std::string::npos; place = json.find(NOT_A_NUMBER, place))
    {
        json.replace(place, NOT_A_NUMBER.size(), "\tnull");
    }

    return json;
}

std::expected<Graph, std::string> GraphReader::read(std::string_view file)
{
    auto document = parse(to_json(file));
    if (!document)
    {
        return std::unexpected{std::move(document.error())};
    }

    auto graphs = read_list(find(document.value(), "Graphs"));
    if (graphs.size() != 1)
    {
        return std::unexpected{DAMAGED};
    }

    auto graph = read_graph(graphs.front());
    if (!graph)
    {
        return std::unexpected{"This plugin doesn't know some of the graph's steps."};
    }

    return std::move(graph.value());
}

std::expected<std::vector<std::pair<std::string, Graph>>, std::string> GraphReader::read_effects(std::string_view file)
{
    auto document = parse(to_json(file));
    if (!document)
    {
        return std::unexpected{std::move(document.error())};
    }

    std::vector<std::pair<std::string, Graph>> effects{};
    for (auto &&graph : read_list(find(document.value(), "Graphs")))
    {
        GraphValues values{graph};
        for (auto &&processor : read_list(find(graph, "m_Processors")))
        {
            auto effect = read_effect(graph, processor, values);
            if (effect)
            {
                Graph single{.steps = {{.command = MixCommand::Process, .output = MIX_OUTPUT}}};
                single.effects.emplace_back(std::move(effect.value()));
                effects.emplace_back(read_text(find(processor, "m_name")), std::move(single));
            }
        }
    }

    return effects;
}

std::expected<std::string, std::string> GraphReader::read_presets(std::string_view file)
{
    auto document = parse(to_json(file));
    if (!document)
    {
        return std::unexpected{std::move(document.error())};
    }

    std::string text{};
    for (auto &&preset : read_list(find(document.value(), "dsp_presets")))
    {
        // The number of a preset that isn't in `dsp_presets.txt`.
        constexpr auto NO_INDEX = -1.0;

        constexpr auto LINEAR_TYPE = 1.0;
        if (read_number(find(preset, "index")) != NO_INDEX || read_number(find(preset, "type")) != LINEAR_TYPE)
        {
            continue;
        }

        text += std::format("{{ \"{}\" LINEAR", read_text(find(preset, "Name")));
        for (auto &&name : {"mix_min", "mix_max", "duration", "fade", "db_min", "db_mixdrop"})
        {
            text += std::format(" {}", (float)read_number(find(preset, name)).value_or(0.0));
        }

        for (auto &&processor : read_list(find(preset, "processors")))
        {
            // In the order of the engine's numbers for them.
            constexpr std::array EFFECT_NAMES{
                "NULL"sv, "DLY"sv, "RVA"sv, "FLT"sv, "CRS"sv, "PTC"sv, "ENV"sv, "LFO"sv, "EFO"sv, "MDY"sv, "DFR"sv, "AMP"sv
            };

            auto type = read_number(find(processor, "type")).value_or(-1.0);
            if (type < 0.0 || type >= (double)EFFECT_NAMES.size())
            {
                return std::unexpected{DAMAGED};
            }

            text += std::format(" {{ {}", EFFECT_NAMES[(std::size_t)type]);
            for (auto &&value : read_list(find(processor, "params")))
            {
                text += std::format(" {}", (float)read_number(value).value_or(0.0));
            }

            text += " }";
        }

        text += " }\n";
    }

    return text;
}

} // namespace source_dsp
