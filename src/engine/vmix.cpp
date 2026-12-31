#include "vmix.hpp"

#include "active_random.hpp"
#include "decoder.hpp"
#include "engine.hpp"
#include "graph_file.hpp"
#include "library.hpp"
#include "pe_image.hpp"
#include "source2_types.hpp"
#include "utility.hpp"

#include <Zydis/Zydis.h>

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
#include <functional>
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

constexpr std::int32_t STEREO = 2;

// Settings are numbers when their names say so. The rest are switches and choices.
bool is_number(std::string_view setting)
{
    auto name = setting.substr(setting.rfind('.') + 1);

    return name.starts_with("m_fl") || name == "m_freq";
}

// Whether the effects run one after another, without branches.
bool is_chain(const Graph &graph) noexcept
{
    std::size_t effect_count{};
    std::size_t buffer{};
    for (auto &&step : graph.steps)
    {
        bool is_effect = step.command == MixCommand::Process;
        bool is_next   = is_effect ? step.effect == effect_count : step.command == MixCommand::Copy;
        if (step.input != buffer || !is_next)
        {
            return false;
        }

        effect_count += is_effect ? 1 : 0;
        buffer        = step.output;
    }

    return effect_count == graph.effects.size() && buffer == MIX_OUTPUT;
}

// Turns numbers that are far too quiet to hear into 0. The CPU is several times slower with those, and the end of a reverb is full of them.
class DenormalScope
{
public:
    DenormalScope() noexcept : m_old_mode{_mm_getcsr()} { _mm_setcsr(m_old_mode | _MM_FLUSH_ZERO_ON | _MM_DENORMALS_ZERO_ON); }
    ~DenormalScope() { _mm_setcsr(m_old_mode); }

    DenormalScope(const DenormalScope &)             = delete;
    DenormalScope &operator= (const DenormalScope &) = delete;

private:
    std::uint32_t m_old_mode{};
};

// A new flanger fades its movement in over the first blocks with sound, but in steps that crackle. This gets that over with, using sound that's too
// quiet to hear, and then plays silence until that's out of its echoes.
void settle_flanger(CAudioProcessor *processor, std::int32_t channel_count)
{
    constexpr std::size_t                                    SOUND_BLOCKS = 16;
    constexpr std::size_t                                    MAX_BLOCKS   = 400;
    constexpr auto                                           SOUND_LEVEL  = 0.001f;
    constexpr auto                                           LOWEST_LEVEL = 0.5f / SAMPLE_SCALE;
    bool                                                     has_sound    = true;
    alignas(16) std::array<float, 2 * MixChain::FRAME_COUNT> buffer{};
    for (std::size_t i{}; i < MAX_BLOCKS && has_sound; ++i)
    {
        buffer.fill(i < SOUND_BLOCKS ? SOUND_LEVEL : 0.0f);
        get_virtual<ProcessFn>(processor, PROCESS_INDEX)(processor, buffer.data(), buffer.data(), channel_count);
        has_sound = i < SOUND_BLOCKS || std::ranges::any_of(buffer, [](float sample) { return std::abs(sample) >= LOWEST_LEVEL; });
    }
}

} // namespace

MixChain::~MixChain()
{
    for (auto &&processor : m_processors)
    {
        if (processor.object != nullptr)
        {
            // The DLL allocated it, so the DLL has to free it too.
            constexpr std::uint32_t FREE_MEMORY = 1;
            get_virtual<DestroyProcessorFn>(processor.object, DESTROY_PROCESSOR_INDEX)(processor.object, FREE_MEMORY);
        }
    }
}

void MixChain::process(std::span<StereoSample, FRAME_COUNT> frames)
{
    auto read_frames = [&](Buffer &buffer) noexcept
    {
        for (std::size_t i{}; i < FRAME_COUNT; ++i)
        {
            buffer[i]               = (float)frames[i].left / SAMPLE_SCALE;
            buffer[FRAME_COUNT + i] = (float)frames[i].right / SAMPLE_SCALE;
        }
    };

    auto &result       = m_buffers[MIX_OUTPUT];
    auto  write_frames = [&](std::size_t right_start, bool adds_input) noexcept
    {
        for (std::size_t i{}; i < FRAME_COUNT; ++i)
        {
            auto input = adds_input ? frames[i] : StereoSample{};
            frames[i]  = {
                .left  = input.left + (std::int32_t)std::lround(result[i] * SAMPLE_SCALE),
                .right = input.right + (std::int32_t)std::lround(result[right_start + i] * SAMPLE_SCALE),
            };
        }
    };

    auto run_added = [&](std::span<std::uint8_t> effects)
    {
        if (effects.empty())
        {
            return;
        }

        read_frames(result);
        for (auto &&effect : effects)
        {
            run_effect({.command = MixCommand::Process, .input = MIX_OUTPUT, .output = MIX_OUTPUT, .effect = effect}, STEREO);
        }

        write_frames(FRAME_COUNT, false);
    };

    DenormalScope     denormal_scope{};
    ActiveRandomScope random_scope{m_random};
    run_added(m_first);

    auto &source = m_buffers.front();
    read_frames(source);

    if (m_channel_count == 1)
    {
        // The game puts both sides together at half the volume.
        for (std::size_t i{}; i < FRAME_COUNT; ++i)
        {
            source[i] = (source[i] + source[FRAME_COUNT + i]) * 0.5f;
        }
    }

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
            run_effect(step, m_channel_count);

            break;
        }
        }
    }

    write_frames(m_channel_count == 1 ? 0 : FRAME_COUNT, m_adds_input);
    run_added(m_last);
}

void MixChain::run_effect(const MixStep &step, std::int32_t channel_count)
{
    auto &input         = m_buffers[step.input];
    auto &output        = m_buffers[step.output];
    auto &[object, mix] = m_processors[step.effect];
    if (step.command == MixCommand::Sidechain)
    {
        if (object != nullptr)
        {
            get_virtual<ProcessSidechainFn>(object, PROCESS_SIDECHAIN_INDEX)(object, input.data(), channel_count);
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

    auto dry = output;

    // The game uses the same samples for the input and the output, and some effects need that.
    get_virtual<ProcessFn>(object, PROCESS_INDEX)(object, is_generator ? nullptr : output.data(), output.data(), channel_count);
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
        found.vtable    = image.find_vtable(name);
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

    // Without this, only presets with recordings don't work.
    auto find_convolver = [&]
    {
        mix->find_convolver(image);

        return true;
    };
    run_guarded(find_convolver);

    return mix;
}

void VMix::find_convolver(Image64 &image)
{
    auto **vtable         = image.find_vtable("CConvolutionAudioProcessor");
    auto **factory_vtable = image.find_vtable("CSoundsystemProcessorFactory");
    if (vtable == nullptr || factory_vtable == nullptr)
    {
        return;
    }

    // This function gets the convolver from the effect first.
    Decoder   decoder{Architecture::X64};
    std::span tail_frames{(std::byte *)vtable[TAIL_FRAMES_INDEX], ZYDIS_MAX_INSTRUCTION_LENGTH};
    auto      get_convolver = decoder.decode(tail_frames);
    if (!get_convolver)
    {
        return;
    }

    auto  operands = decoder.decode_operands(get_convolver.value());
    auto &source   = operands[1];
    if (get_convolver->info.mnemonic != ZYDIS_MNEMONIC_MOV
        || operands[0].type != ZYDIS_OPERAND_TYPE_REGISTER
        || operands[0].size != 64
        || source.type != ZYDIS_OPERAND_TYPE_MEMORY
        || source.mem.base != ZYDIS_REGISTER_RCX
        || source.mem.index != ZYDIS_REGISTER_NONE
        // That's the vtable, so it'd be another function.
        || source.mem.disp.value == 0)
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

    // Before the message, it divides the length by 512 and stores that in the effect. It's how many blocks it keeps playing without any sound.
    auto *start = find_function_start(uses.front());
    if (start == nullptr)
    {
        return;
    }

    std::optional<std::int64_t> tail_blocks_offset{};
    auto                        block_count = ZYDIS_REGISTER_NONE;
    auto                        visit       = [&](auto &&instruction)
    {
        constexpr std::uint64_t BLOCK_SHIFT = 9;
        auto                    used        = decoder.decode_operands(instruction);
        auto                   &target      = used[0];
        bool                    is_register = target.type == ZYDIS_OPERAND_TYPE_REGISTER;
        if (instruction.info.mnemonic == ZYDIS_MNEMONIC_SAR
            && is_register
            && used[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE
            && used[1].imm.value.u == BLOCK_SHIFT)
        {
            block_count = target.reg.value;
        }
        else if (instruction.info.mnemonic == ZYDIS_MNEMONIC_CALL
                 || (is_register && target.reg.value == block_count && (target.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0))
        {
            block_count = ZYDIS_REGISTER_NONE;
        }
        else if (instruction.info.mnemonic == ZYDIS_MNEMONIC_MOV
                 && target.type == ZYDIS_OPERAND_TYPE_MEMORY
                 && target.mem.base != ZYDIS_REGISTER_RSP
                 && block_count != ZYDIS_REGISTER_NONE
                 && used[1].type == ZYDIS_OPERAND_TYPE_REGISTER
                 && used[1].reg.value == block_count)
        {
            tail_blocks_offset = target.mem.disp.value;
        }

        return !tail_blocks_offset;
    };
    if (!decoder.for_each({start, uses.front()}, visit) || !tail_blocks_offset)
    {
        return;
    }

    auto       references = decode_references(start);
    auto       message    = std::ranges::find_first_of(references, image.find_strings(LOADED_MESSAGE), {}, &Reference::target);
    std::byte *load{};
    for (auto &&reference : std::ranges::subrange{references.begin(), message})
    {
        load = reference.kind == ReferenceKind::Call ? reference.target : load;
    }

    if (message != references.end())
    {
        m_load_recording     = (LoadRecordingFn)load;
        m_convolver_offset   = source.mem.disp.value;
        m_tail_blocks_offset = tail_blocks_offset.value();
        m_factory_vtable     = factory_vtable;
    }
}

SchemaClass *VMix::find_class(std::string_view name)
{
    auto known = m_schema_classes.find(name);
    if (known != m_schema_classes.end())
    {
        return known->second;
    }

    // Other tables have the name too, but only this one has a size and fields after it.
    Image64 image{(HMODULE)m_library.module()};
    for (auto &&text : image.find_strings(name))
    {
        for (auto &&pointer : image.find_pointers(text))
        {
            auto *info = (SchemaClass *)(pointer - offsetof(SchemaClass, name));
            if (image.contains(info)
                && image.contains(info + 1)
                && info->size != 0
                && info->field_count != 0
                && image.contains(info->fields)
                && image.contains(info->fields + info->field_count)
                && image.contains(info->fields->name))
            {
                m_schema_classes.emplace(name, info);

                return info;
            }
        }
    }

    return nullptr;
}

std::optional<std::size_t> VMix::find_offset(const SchemaClass *info, std::string_view setting)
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
        if (!inner)
        {
            return {};
        }

        return (std::size_t)field.offset + start + inner.value();
    }

    return {};
}

std::optional<std::uint8_t> VMix::find_choice(std::string_view name)
{
    // Every zero in the DLL would match.
    if (name.empty())
    {
        return {};
    }

    auto known = m_choices.find(name);
    if (known != m_choices.end())
    {
        return known->second;
    }

    Image64 image{(HMODULE)m_library.module()};
    for (auto &&text : image.find_strings(name))
    {
        for (auto &&pointer : image.find_pointers(text))
        {
            // The number comes right after the name.
            auto value = *((std::int64_t *)pointer + 1);
            if (value >= 0 && value <= UINT8_MAX)
            {
                return m_choices.emplace(name, (std::uint8_t)value).first->second;
            }
        }
    }

    return {};
}

std::optional<MixGraph> VMix::prepare(const Graph &graph)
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

    prepared.effects.limit       = MAX_PROCESSOR_COUNT;
    prepared.effects.can_reorder = is_chain(graph);
    prepared.steps               = graph.steps;
    prepared.channel_count       = graph.channel_count;

    return prepared;
}

std::unique_ptr<MixChain> VMix::create(const MixGraph &graph, const PresetValues &values, std::uint32_t seed) const
{
    auto              chain = std::make_unique<MixChain>(seed);
    ActiveRandomScope random_scope{chain->m_random};
    chain->m_channel_count = graph.channel_count;
    chain->m_adds_input    = graph.adds_input;

    auto create_processor =
        [&](ProcessorType type, std::span<const std::byte> settings, const ProcessorValues &own_values, std::int32_t channel_count)
    {
        auto  known = std::ranges::find(MIX_EFFECTS, type, &MixEffect::type);
        auto &found = m_classes[(std::size_t)(known - MIX_EFFECTS.begin())];

        // The game reads the settings from an object of theirs. The rest of it is names and links to controls, which can stay empty.
        alignas(16) std::array<std::byte, MAX_OBJECT_SIZE> object{};
        std::memcpy(object.data(), &found.vtable, sizeof(found.vtable));
        std::ranges::copy(settings, object.begin() + (std::ptrdiff_t)found.settings_offset);
        for (std::size_t j{}; j < found.settings.size(); ++j)
        {
            auto *setting = object.data() + found.settings_offset + found.settings[j].offset;
            if (found.settings[j].is_float)
            {
                std::memcpy(setting, &own_values[j], sizeof(float));
            }
            else
            {
                *setting = (std::byte)own_values[j];
            }
        }

        SoundFormat                  format{.channel_count = channel_count};
        CSoundsystemProcessorFactory factory{.vtable = m_factory_vtable};

        auto *processor = ((CreateProcessorFn)found.vtable[CREATE_PROCESSOR_INDEX])(object.data(), &factory, &format);
        if (type == ProcessorType::MixFlanger)
        {
            settle_flanger(processor, channel_count);
        }

        return processor;
    };

    auto own_count = graph.settings.size();
    for (std::size_t i{}; i < own_count; ++i)
    {
        auto &processor = chain->m_processors.emplace_back(nullptr, graph.mixes[i]);
        if (values.is_off[i])
        {
            continue;
        }

        processor.object = create_processor(graph.effects.types[i], graph.settings[i], values.processors[i], graph.channel_count);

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

    // How many of the preset's own effects still need a step.
    std::size_t own_left{};

    // The rest of the graph's steps.
    std::span steps{graph.steps};

    if (std::ranges::all_of(std::span{values.is_off}.first(own_count), std::identity{}))
    {
        // Only added effects are left, and they get the sound as it is.
        chain->m_steps         = {{.command = MixCommand::Copy, .input = 0, .output = MIX_OUTPUT}};
        chain->m_channel_count = STEREO;
        chain->m_adds_input    = false;
        steps                  = {};
    }
    else if (graph.effects.can_reorder)
    {
        own_left = own_count;
    }

    for (auto &&place : values.order)
    {
        if (place < own_count)
        {
            if (own_left > 0)
            {
                // The graph's steps stay where they are, and each one only gets another effect.
                auto copy_count = (std::size_t)(std::ranges::find(steps, MixCommand::Process, &MixStep::command) - steps.begin());
                chain->m_steps.append_range(steps.first(copy_count + 1));
                chain->m_steps.back().effect = place;
                steps                        = steps.subspan(copy_count + 1);
                --own_left;
            }

            continue;
        }

        auto *addition = graph.effects.find_addition(values.added[place]);
        if (addition == nullptr || values.is_off[place])
        {
            continue;
        }

        bool is_between    = own_left > 0 && own_left < own_count;
        auto channel_count = is_between ? graph.channel_count : STEREO;
        auto effect        = (std::uint8_t)chain->m_processors.size();
        chain->m_processors.emplace_back(
            create_processor(addition->type, addition->settings, values.processors[place], channel_count), addition->mix
        );

        if (is_between)
        {
            auto buffer = chain->m_steps.back().output;
            chain->m_steps.emplace_back(MixCommand::Process, buffer, buffer, effect);
        }
        else
        {
            (own_left > 0 ? chain->m_first : chain->m_last).emplace_back(effect);
        }
    }

    chain->m_steps.append_range(steps);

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
    DenormalScope     denormal_scope{};
    ActiveRandomScope random_scope{random};

    return run_guarded(play);
}

} // namespace source_dsp
