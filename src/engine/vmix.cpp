#include "vmix.hpp"

#include "active_random.hpp"
#include "engine.hpp"
#include "graph_file.hpp"
#include "library.hpp"
#include "pe_image.hpp"
#include "source2_types.hpp"
#include "utility.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <pmmintrin.h>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>
#include <Windows.h>
#include <xmmintrin.h>

namespace source_dsp
{

namespace
{

constexpr auto UNKNOWN_VERSION = "This plugin doesn't know this version of `soundsystem.dll`.";

// Enough for the settings object of every effect.
constexpr std::size_t MAX_OBJECT_SIZE = 256;

// Every recording has two.
constexpr std::int32_t RECORDING_CHANNEL_COUNT = 2;

// Settings are numbers when their names say so. The rest are switches and choices.
bool is_number(std::string_view setting)
{
    auto name = setting.substr(setting.rfind('.') + 1);

    return name.starts_with("m_fl") || name == "m_freq";
}

// A game object starts with a pointer to the functions of its class.
template <class Function>
auto find_virtual(CAudioProcessor *processor, std::size_t index) noexcept
{
    return (Function)(*(void ***)processor)[index];
}

// Turns numbers that are far too quiet to hear into 0. The CPU is several times slower with those, and the end of a reverb is full of them.
class TinyNumberScope
{
public:
    TinyNumberScope() noexcept : m_old_mode{_mm_getcsr()} { _mm_setcsr(m_old_mode | _MM_FLUSH_ZERO_ON | _MM_DENORMALS_ZERO_ON); }
    ~TinyNumberScope() { _mm_setcsr(m_old_mode); }

    TinyNumberScope(const TinyNumberScope &)             = delete;
    TinyNumberScope &operator= (const TinyNumberScope &) = delete;

private:
    std::uint32_t m_old_mode{};
};

} // namespace

MixChain::~MixChain()
{
    for (auto &&processor : m_processors)
    {
        if (processor.object != nullptr)
        {
            // The DLL allocated it, so the DLL has to free it too.
            constexpr std::uint32_t FREE_MEMORY = 1;
            find_virtual<DestroyProcessorFn>(processor.object, DESTROY_PROCESSOR_INDEX)(processor.object, FREE_MEMORY);
        }
    }
}

void MixChain::process(std::span<StereoSample, FRAME_COUNT> frames)
{
    auto &source = m_buffers.front();
    for (std::size_t i{}; i < FRAME_COUNT; ++i)
    {
        source[i]               = (float)frames[i].left / SAMPLE_SCALE;
        source[FRAME_COUNT + i] = (float)frames[i].right / SAMPLE_SCALE;
    }

    if (m_channel_count == 1)
    {
        // The game puts both sides together at half the volume.
        for (std::size_t i{}; i < FRAME_COUNT; ++i)
        {
            source[i] = (source[i] + source[FRAME_COUNT + i]) * 0.5f;
        }
    }

    TinyNumberScope   number_scope{};
    ActiveRandomScope random_scope{m_random};
    for (auto &&step : m_steps)
    {
        auto &input  = m_buffers[step.input];
        auto &output = m_buffers[step.output];
        switch (step.command)
        {
        case MixCommand::Copy:
        {
            std::ranges::transform(input, output.begin(), [&](float sample) noexcept { return sample * step.volume; });

            break;
        }

        case MixCommand::Add:
        {
            std::ranges::transform(input, output, output.begin(), [&](float added, float sample) noexcept { return sample + added * step.volume; });

            break;
        }

        case MixCommand::Process:
        case MixCommand::Generate:
        case MixCommand::Sidechain:
        {
            run_effect(step);

            break;
        }
        }
    }

    auto       &result      = m_buffers[MIX_OUTPUT];
    std::size_t right_start = m_channel_count == 1 ? 0 : FRAME_COUNT;
    for (std::size_t i{}; i < FRAME_COUNT; ++i)
    {
        auto input = m_adds_input ? frames[i] : StereoSample{};
        frames[i]  = {
            .left  = input.left + (std::int32_t)std::lround(result[i] * SAMPLE_SCALE),
            .right = input.right + (std::int32_t)std::lround(result[right_start + i] * SAMPLE_SCALE),
        };
    }
}

void MixChain::run_effect(const MixStep &step)
{
    auto &input         = m_buffers[step.input];
    auto &output        = m_buffers[step.output];
    auto &[object, mix] = m_processors[step.effect];
    if (step.command == MixCommand::Sidechain)
    {
        if (object != nullptr)
        {
            find_virtual<ProcessSidechainFn>(object, PROCESS_SIDECHAIN_INDEX)(object, input.data(), m_channel_count);
        }

        return;
    }

    bool is_generator = step.command == MixCommand::Generate;
    if (is_generator)
    {
        output.fill(0.0f);
    }
    else if (&input != &output)
    {
        output = input;
    }

    if (object == nullptr)
    {
        return;
    }

    // The game uses the same samples for the input and the output, and some effects need that.
    auto dry = output;
    find_virtual<ProcessFn>(object, PROCESS_INDEX)(object, is_generator ? nullptr : output.data(), output.data(), m_channel_count);
    if (mix < 1.0f)
    {
        std::ranges::transform(dry, output, output.begin(), [&](float before, float after) noexcept { return before * (1.0f - mix) + after * mix; });
    }
}

std::expected<std::shared_ptr<VMix>, std::string> VMix::load(const std::filesystem::path &bin_directory)
{
    auto library = Library::load(bin_directory / "soundsystem.dll", "tier0.dll");
    if (!library)
    {
        return std::unexpected{std::move(library.error())};
    }

    auto mix       = std::make_shared<VMix>(Key{});
    mix->m_library = std::move(library.value());

    Image64 image{(HMODULE)mix->m_library.module()};
    if (!redirect_random(image, "tier0.dll"))
    {
        return std::unexpected{UNKNOWN_VERSION};
    }

    for (std::size_t i{}; i < MIX_EFFECTS.size(); ++i)
    {
        auto &effect    = MIX_EFFECTS[i];
        auto &found     = mix->m_classes[i];
        auto  name      = std::format("CVMix{}ProcessorDesc", effect.name);
        auto *info      = mix->find_class(name);
        auto  offset    = mix->find_offset(info, "m_desc");
        found.vtable    = image.find_vtable(std::format(".?AV{}@@", name));
        bool is_missing = found.vtable == nullptr || info == nullptr || !offset;
        if (!is_missing)
        {
            // Two of the effects have different names for their settings.
            found.size            = (std::size_t)info->size;
            found.settings_offset = offset.value();
            found.settings_class  = mix->find_class(
                effect.type == ProcessorType::MixPlateReverb ? "VMixPlateverbDesc_t"
                : effect.type == ProcessorType::MixBoxverb2  ? "VMixBoxverbDesc_t"
                                                             : std::format("VMix{}Desc_t", effect.name)
            );
            is_missing = found.size > MAX_OBJECT_SIZE;
        }

        for (std::size_t j{}; j < effect.settings.size() && !effect.settings[j].empty() && !is_missing; ++j)
        {
            auto setting = mix->find_offset(found.settings_class, effect.settings[j]);
            is_missing   = !setting || found.settings_offset + setting.value() + sizeof(float) > found.size;
            if (!is_missing)
            {
                found.settings.emplace_back(Setting{.offset = setting.value(), .is_float = is_number(effect.settings[j])});
            }
        }

        if (is_missing)
        {
            return std::unexpected{UNKNOWN_VERSION};
        }
    }

    mix->find_convolver();

    return mix;
}

void VMix::find_convolver()
{
    Image64 image{(HMODULE)m_library.module()};
    auto  **vtable         = image.find_vtable(".?AVCConvolutionAudioProcessor@@");
    auto  **factory_vtable = image.find_vtable(".?AVCSoundsystemProcessorFactory@@");
    if (vtable == nullptr || factory_vtable == nullptr)
    {
        return;
    }

    // This function gets the convolver first, and its offset comes right after these bytes.
    constexpr auto GET_CONVOLVER = std::to_array<std::uint8_t>({0x48, 0x8B, 0x81});

    auto         *code = (const std::uint8_t *)vtable[TAIL_FRAMES_INDEX];
    std::uint32_t offset{};
    std::memcpy(&offset, code + GET_CONVOLVER.size(), sizeof(offset));
    if (!std::ranges::equal(GET_CONVOLVER, std::span{code, GET_CONVOLVER.size()}))
    {
        return;
    }

    // The game prints this right after it loads a recording.
    constexpr std::string_view LOADED_MESSAGE = "Vmix Convolution node (re)loaded IR vsnd.\n";

    auto [uses] = image.find_string_uses({LOADED_MESSAGE});
    if (uses.empty())
    {
        return;
    }

    // Before the message, it stores how many blocks the effect keeps playing without any sound. The offset of that comes right after these bytes.
    constexpr auto SET_TAIL_BLOCKS = std::to_array<std::uint8_t>({0xC1, 0xF8, 0x09, 0x89, 0x43});

    auto     *start    = find_function_start(uses.front());
    std::span function = {(const std::uint8_t *)start, (const std::uint8_t *)uses.front()};
    auto      set_tail = std::ranges::search(function, SET_TAIL_BLOCKS);
    if (set_tail.empty())
    {
        return;
    }

    auto  references = decode_references(start);
    auto  message    = std::ranges::find_first_of(references, image.find_strings(LOADED_MESSAGE), {}, &Reference::target);
    auto *load       = (std::byte *)nullptr;
    for (auto &&reference : std::ranges::subrange{references.begin(), message})
    {
        load = reference.kind == ReferenceKind::Call ? reference.target : load;
    }

    if (message != references.end())
    {
        m_load_recording     = (LoadRecordingFn)load;
        m_convolver_offset   = offset;
        m_tail_blocks_offset = *set_tail.end();
        m_factory_vtable     = factory_vtable;
    }
}

const SchemaClass *VMix::find_class(std::string_view name) const
{
    // Other tables have the name too, but only this one has a size and fields after it.
    Image64 image{(HMODULE)m_library.module()};
    for (auto &&text : image.find_strings(name))
    {
        for (auto &&pointer : image.find_pointers(text))
        {
            auto *info = (const SchemaClass *)((const std::byte *)pointer - offsetof(SchemaClass, name));
            if (image.contains(info)
                && image.contains(info + 1)
                && info->size != 0
                && info->field_count != 0
                && image.contains(info->fields)
                && image.contains(info->fields + info->field_count)
                && image.contains(info->fields->name))
            {
                return info;
            }
        }
    }

    return nullptr;
}

std::optional<std::size_t> VMix::find_offset(const SchemaClass *info, std::string_view setting) const
{
    if (info == nullptr)
    {
        return {};
    }

    auto             end  = setting.find('.');
    std::string_view name = setting.substr(0, end);
    for (auto &&field : std::span{info->fields, info->field_count})
    {
        if (field.name != name)
        {
            continue;
        }

        if (end == std::string_view::npos)
        {
            return (std::size_t)field.offset;
        }

        // Filters are the only settings inside of others. The equalizer has a list of them and `Dynamics3Band` has a list of bands, which have a
        // number first.
        auto        inner_name = setting.substr(end + 1);
        std::size_t number{};
        auto [rest, error] = std::from_chars(inner_name.data(), inner_name.data() + inner_name.size(), number);
        bool  is_list      = error == std::errc{};
        auto  inner_class  = !is_list ? "VMixFilterDesc_t" : name == "m_bandDesc" ? "VMixDynamicsBand_t" : "VMixEQFilterDesc_t";
        auto *class_info   = find_class(inner_class);
        if (class_info == nullptr)
        {
            return {};
        }

        std::size_t start{};
        if (is_list)
        {
            constexpr std::size_t LARGEST_COUNT = 8;
            if (number >= LARGEST_COUNT || inner_name.size() < 3)
            {
                return {};
            }

            start      = number * (std::size_t)class_info->size;
            inner_name = inner_name.substr(2);
        }

        // The equalizer's filters keep most of their settings in the class that all filters share.
        auto inner = find_offset(class_info, inner_name).or_else([&] { return find_offset(find_class("VMixFilterDesc_t"), inner_name); });

        return inner ? std::optional{(std::size_t)field.offset + start + inner.value()} : std::nullopt;
    }

    return {};
}

std::optional<std::uint8_t> VMix::find_choice(std::string_view name) const
{
    Image64 image{(HMODULE)m_library.module()};
    for (auto &&text : image.find_strings(name))
    {
        for (auto &&pointer : image.find_pointers(text))
        {
            // The number comes right after the name.
            auto value = *((const std::int64_t *)pointer + 1);
            if (value >= 0 && value <= UINT8_MAX)
            {
                return (std::uint8_t)value;
            }
        }
    }

    return {};
}

std::optional<MixGraph> VMix::prepare(const Graph &graph) const
{
    if (graph.effects.empty() || graph.effects.size() > MAX_PROCESSOR_COUNT)
    {
        return {};
    }

    MixGraph prepared{};
    for (std::size_t i{}; i < graph.effects.size(); ++i)
    {
        auto &effect = graph.effects[i];
        auto  known  = std::ranges::find_if(
            MIX_EFFECTS, [&](auto &&candidate) { return effect.class_name == std::format("CVMix{}ProcessorDesc", candidate.name); }
        );
        if (known == MIX_EFFECTS.end())
        {
            return {};
        }

        // Without its recording, a convolution reverb does nothing.
        if (known->type == ProcessorType::MixConvolution && (effect.recording == nullptr || m_load_recording == nullptr))
        {
            return {};
        }

        auto                  &found = m_classes[(std::size_t)(known - MIX_EFFECTS.begin())];
        std::vector<std::byte> settings(found.size - found.settings_offset);
        for (auto &&[name, value] : effect.settings)
        {
            auto offset = find_offset(found.settings_class, name);
            if (!offset || offset.value() + (is_number(name) ? sizeof(float) : 1) > settings.size())
            {
                return {};
            }

            auto write = [&](auto &&setting) { std::memcpy(settings.data() + offset.value(), &setting, sizeof(setting)); };

            auto *choice_name = std::get_if<std::string>(&value);
            auto *is_on       = std::get_if<bool>(&value);
            if (choice_name != nullptr)
            {
                auto choice = find_choice(*choice_name);
                if (!choice)
                {
                    return {};
                }

                write(choice.value());
            }
            else if (is_on != nullptr)
            {
                write(*is_on);
            }
            else if (is_number(name))
            {
                write(std::get<float>(value));
            }
            else
            {
                // Choices without names are small numbers, and the rest of their memory is already 0.
                write((std::uint8_t)std::clamp(std::get<float>(value), 0.0f, 255.0f));
            }
        }

        for (std::size_t j{}; j < found.settings.size(); ++j)
        {
            auto &setting = found.settings[j];
            auto &value   = prepared.effects.values.processors[i][j];
            if (setting.is_float)
            {
                std::memcpy(&value, settings.data() + setting.offset, sizeof(value));
            }
            else
            {
                value = (float)settings[setting.offset];
            }
        }

        prepared.effects.types[i] = known->type;
        prepared.settings.emplace_back(std::move(settings));
        prepared.mixes.emplace_back(effect.mix);
        prepared.recordings.emplace_back(effect.recording);
    }

    prepared.steps         = graph.steps;
    prepared.channel_count = graph.channel_count;

    return prepared;
}

std::unique_ptr<MixChain> VMix::create(const MixGraph &graph, const PresetValues &values, std::uint32_t seed) const
{
    auto              chain = std::make_unique<MixChain>(seed);
    ActiveRandomScope random_scope{chain->m_random};
    chain->m_steps         = graph.steps;
    chain->m_channel_count = graph.channel_count;
    chain->m_adds_input    = graph.adds_input;
    for (std::size_t i{}; i < graph.settings.size(); ++i)
    {
        auto &processor = chain->m_processors.emplace_back(nullptr, graph.mixes[i]);
        if (values.is_off[i])
        {
            continue;
        }

        auto  known = std::ranges::find(MIX_EFFECTS, graph.effects.types[i], &MixEffect::type);
        auto &found = m_classes[(std::size_t)(known - MIX_EFFECTS.begin())];

        // The game reads the settings from an object of theirs. The rest of it is names and links to controls, which can stay empty.
        alignas(16) std::array<std::byte, MAX_OBJECT_SIZE> object{};
        std::memcpy(object.data(), &found.vtable, sizeof(found.vtable));
        std::ranges::copy(graph.settings[i], object.begin() + (std::ptrdiff_t)found.settings_offset);
        for (std::size_t j{}; j < found.settings.size(); ++j)
        {
            auto *setting = object.data() + found.settings_offset + found.settings[j].offset;
            if (found.settings[j].is_float)
            {
                std::memcpy(setting, &values.processors[i][j], sizeof(float));
            }
            else
            {
                *setting = (std::byte)values.processors[i][j];
            }
        }

        SoundFormat                  format{.channel_count = graph.channel_count};
        CSoundsystemProcessorFactory factory{m_factory_vtable};
        processor.object = ((CreateProcessorFn)found.vtable[CREATE_PROCESSOR_INDEX])(object.data(), &factory, &format);

        auto &recording = graph.recordings[i];
        if (recording != nullptr)
        {
            auto *convolver = *(void **)((std::byte *)processor.object + m_convolver_offset);
            m_load_recording(
                convolver, (std::int32_t)recording->left.size(), RECORDING_CHANNEL_COUNT, recording->left.data(), recording->right.data()
            );

            // The game does this too, or the reverb would stop as soon as the sound does.
            auto tail_blocks = (std::int32_t)((recording->left.size() + MixChain::FRAME_COUNT - 1) / MixChain::FRAME_COUNT);
            std::memcpy((std::byte *)processor.object + m_tail_blocks_offset, &tail_blocks, sizeof(tail_blocks));
        }
    }

    return chain;
}

bool VMix::try_graph(const MixGraph &graph, const PresetValues &values, std::span<StereoSample> frames) const
{
    // Far louder than any real preset gets.
    constexpr std::int32_t LIMIT = 32768 * 16;

    auto play = [&]
    {
        auto chain = create(graph, values, DEFAULT_SEED);
        for (std::size_t i{}; i + MixChain::FRAME_COUNT <= frames.size(); i += MixChain::FRAME_COUNT)
        {
            auto block = frames.subspan(i).first<MixChain::FRAME_COUNT>();
            chain->process(block);

            // Without `std::abs`, because NaN turns into the lowest number, which has no positive one.
            auto is_normal = [](std::int32_t sample) noexcept { return sample >= -LIMIT && sample <= LIMIT; };
            if (!std::ranges::all_of(block, [&](auto &&frame) { return is_normal(frame.left) && is_normal(frame.right); }))
            {
                return false;
            }
        }

        return true;
    };

    // A crash skips the inner scopes, so these restore everything.
    Random            random{};
    TinyNumberScope   number_scope{};
    ActiveRandomScope random_scope{random};

    return run_guarded(play);
}

} // namespace source_dsp
