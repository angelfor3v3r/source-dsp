#include "engine.hpp"

#include "active_random.hpp"
#include "library.hpp"
#include "pe_image.hpp"
#include "preset_file.hpp"
#include "source_types.hpp"
#include "utility.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <numbers>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <Windows.h>

namespace source_dsp
{

namespace
{

// The SDK's name for a grow size that says the memory belongs to someone else, so the engine doesn't free it.
constexpr std::int32_t EXTERNAL_BUFFER_MARKER = -1;

constexpr std::int32_t NO_SLOT                = -1;
constexpr std::size_t  STUB_VTABLE_SIZE       = 256;
constexpr std::size_t  READ_FILE_VTABLE_INDEX = 14;

// The kinds of presets that run their effects one after another. The engine loads those with a single effect as the first kind, which never plays a
// second one.
constexpr std::int32_t SIMPLE_PRESET = 0;
constexpr std::int32_t LINEAR_PRESET = 1;

// Which of an oscillator's values is its volume.
constexpr std::size_t OSCILLATOR_VOLUME = 3;

static_assert(PresetEntry::PROCESSOR_COUNT <= MAX_PROCESSOR_COUNT);

// How much memory a console variable takes up.
constexpr std::size_t CONSOLE_VARIABLE_SIZE = 0x90;

// The game's defaults for `snd_refdb` and `snd_refdist`. A sound this loud starts to fade at this distance.
constexpr auto REFERENCE_DECIBELS = 60.0f;
constexpr auto REFERENCE_DISTANCE = 36.0f;

// How far away the game uses all of a preset's highest mix, in game units.
constexpr auto FURTHEST_MIX_DISTANCE = 1440.0f;

// Everything the DSP needs from the engine.
struct DspAddresses
{
    std::byte               *initialize{};
    std::byte               *shut_down{};
    std::byte               *allocate{};
    std::byte               *release{};
    std::byte               *process{};
    std::byte               *upsample{};
    std::byte               *audio_device{};
    std::byte               *file_system{};
    std::byte               *preset_count{};
    std::byte               *preset_table{};
    std::byte               *get_distance_gain{};
    std::byte               *speaker_volumes{};
    std::byte               *listener_right{};
    std::byte               *speaker_device{};
    std::vector<std::byte *> slot_ids{};
};

using StubVtable = std::array<void *, STUB_VTABLE_SIZE>;

// Returns 1 for every engine interface call that just needs a yes.
std::uint64_t return_one()
{
    return 1;
}

auto make_stub_vtable()
{
    StubVtable vtable{};
    vtable.fill((void *)&return_one);

    return vtable;
}

// Skips the first `skip` references of a kind and returns the target of the next one, or null.
std::byte *find_target(const std::vector<Reference> &references, ReferenceKind kind, std::size_t skip = 0) noexcept
{
    for (auto &&reference : references)
    {
        if (reference.kind == kind && skip-- == 0)
        {
            return reference.target;
        }
    }

    return nullptr;
}

// Returns the first called function with a reference that matches, or null.
template <class Predicate>
std::byte *find_callee(const std::vector<Reference> &references, Predicate &&matches)
{
    for (auto &&reference : references)
    {
        if (reference.kind == ReferenceKind::Call && std::ranges::any_of(decode_references(reference.target), matches))
        {
            return reference.target;
        }
    }

    return nullptr;
}

// Starts at the engine's log messages and follows the code around them.
std::optional<DspAddresses> find_dsp(const Image64 &image)
{
    auto
        [preset_path_uses,
         preset_failures,
         parse_errors,
         profile_messages,
         initialize_failures,
         gain_messages,
         distance_settings,
         paint_labels,
         mix_labels] = image.find_string_uses({
            "scripts/dsp_presets.txt",
            "WARNING: DSP preset failed to allocate.\n",
            "DSP PARSE ERROR!!! dsp_presets.txt: missing } or too many processors in preset #: %d \n",
            "Start profiling 10,000 calls to DSP\n",
            "WARNING: DSP processor failed to initialize! \n",
            "(gain %1.3f : dist ft %1.1f) ",
            "snd_refdist",
            "MIX_PaintChannels",
            "MIX_MixChannelsToPaintbuffer",
        });
    if (preset_path_uses.empty()
        || preset_failures.empty()
        || parse_errors.empty()
        || profile_messages.empty()
        || gain_messages.empty()
        || distance_settings.empty()
        || paint_labels.empty()
        || mix_labels.empty())
    {
        return {};
    }

    DspAddresses addresses{};
    auto        *preset_path = preset_path_uses.front();
    addresses.file_system    = find_target(decode_references(preset_path), ReferenceKind::Load);
    addresses.preset_count   = find_target(decode_references(find_function_start(preset_failures.front())), ReferenceKind::Compare);

    // The preset parser stores the entry it just read right after this message.
    addresses.preset_table = find_target(decode_references(parse_errors.front()), ReferenceKind::Load);

    // The profiling command runs the DSP right after this message.
    addresses.process      = find_target(decode_references(profile_messages.front()), ReferenceKind::Call);
    addresses.audio_device = find_target(decode_references(addresses.process), ReferenceKind::Load);

    // The function that places sounds prints this message. The distance function it calls is the one that reads the `snd_refdist` setting.
    auto *gain_message          = gain_messages.front();
    auto  setting               = decode_references(find_function_start(distance_settings.front()));
    auto  placing               = decode_references(find_function_start(gain_message));
    addresses.get_distance_gain = find_callee(
        placing,
        [&](auto &&reference)
        {
            return reference.kind == ReferenceKind::Load
                && std::ranges::any_of(
                       setting,
                       [&](auto &&object)
                       {
                           return object.kind == ReferenceKind::Address
                               && reference.target >= object.target
                               && reference.target < object.target + CONSOLE_VARIABLE_SIZE;
                       }
                );
        }
    );

    // After the message, it splits the sound between the speakers. Both functions use the direction to the player's right.
    auto is_listener_right = [&](auto &&reference)
    {
        return reference.kind == ReferenceKind::LoadFloat
            && std::ranges::contains(placing, Reference{.kind = ReferenceKind::Address, .target = reference.target});
    };
    addresses.speaker_volumes = find_callee(decode_references(gain_message), is_listener_right);

    // The speaker function has its own variable for the audio device.
    auto speaker_references  = decode_references(addresses.speaker_volumes);
    addresses.speaker_device = find_target(speaker_references, ReferenceKind::Load);
    auto listener_right      = std::ranges::find_if(speaker_references, is_listener_right);
    if (listener_right != speaker_references.end())
    {
        addresses.listener_right = listener_right->target;
    }

    // The function that paints calls one that mixes the 11.025, 22.05 and 44.1 kHz sounds in turns, and doubles the rate after the first two. The
    // doubling runs for up to three pairs of speakers, so the same call repeats.
    Reference mix_call{.kind = ReferenceKind::Call, .target = find_function_start(mix_labels.front())};
    auto      is_mix_call = [&](auto &&reference) noexcept { return reference == mix_call; };
    auto      mixing      = decode_references(find_callee(decode_references(find_function_start(paint_labels.front())), is_mix_call));
    mixing.erase(mixing.begin(), std::ranges::find_if(mixing, is_mix_call));

    auto doubling    = decode_references(find_target(mixing, ReferenceKind::Call, 1));
    auto front_pair  = find_target(doubling, ReferenceKind::Call, 1);
    auto second_pair = find_target(doubling, ReferenceKind::Call, 2);
    if (front_pair == second_pair)
    {
        addresses.upsample = front_pair;
    }

    for (auto &&failure : initialize_failures)
    {
        // Only the function that sets up the game's own slots marks them all as unused first.
        auto references = decode_references(find_function_start(failure));
        for (auto &&reference : references)
        {
            if (reference.kind == ReferenceKind::StoreMinusOne)
            {
                addresses.slot_ids.emplace_back(reference.target);
            }
        }

        if (addresses.slot_ids.empty())
        {
            continue;
        }

        // It initializes the DSP, then allocates the slots. On failure, it terminates the DSP, which starts by releasing them.
        addresses.initialize = find_target(references, ReferenceKind::Call);
        addresses.allocate   = find_target(references, ReferenceKind::Call, 1);
        addresses.shut_down  = find_target(decode_references(failure), ReferenceKind::Call);
        addresses.release    = find_target(decode_references(addresses.shut_down), ReferenceKind::Call);

        break;
    }

    std::array required{
        addresses.initialize,
        addresses.shut_down,
        addresses.allocate,
        addresses.release,
        addresses.process,
        addresses.upsample,
        addresses.audio_device,
        addresses.file_system,
        addresses.preset_count,
        addresses.preset_table,
        addresses.get_distance_gain,
        addresses.speaker_volumes,
        addresses.speaker_device,
        addresses.listener_right,
    };
    if (std::ranges::contains(required, nullptr))
    {
        return {};
    }

    // These come from different messages, so this catches an engine that's laid out differently.
    if (!std::ranges::contains(decode_references(addresses.initialize), find_function_start(preset_path), &Reference::target))
    {
        return {};
    }

    return addresses;
}

} // namespace

std::expected<std::unique_ptr<Engine>, std::string>
Engine::load(const std::filesystem::path &bin_directory, const std::vector<std::string> &preset_files)
{
    auto engine = std::make_unique<Engine>(Key{});
    auto result = engine->initialize(bin_directory, preset_files);
    if (!result)
    {
        return std::unexpected{std::move(result.error())};
    }

    return engine;
}

std::expected<void, std::string> Engine::initialize(const std::filesystem::path &bin_directory, const std::vector<std::string> &preset_files)
{
    std::int32_t expected_count{};
    for (auto &&file : preset_files)
    {
        auto presets = parse_presets(file);
        if (!presets)
        {
            return std::unexpected{"A preset file is damaged."};
        }

        // The engine can only split brackets from words after a setup step that the game runs at startup, so there are spaces around them.
        for (auto &&preset : presets.value())
        {
            m_presets += std::format("{{ {} {}}}\n", expected_count, preset.settings);
            ++expected_count;
        }
    }

    auto library = Library::load(bin_directory / "engine.dll");
    if (!library)
    {
        return std::unexpected{std::move(library.error())};
    }

    m_library = std::move(library.value());
    Image64 image{(HMODULE)m_library.module()};
    auto    addresses = find_dsp(image);
    if (!addresses || !redirect_random(image, "vstdlib.dll"))
    {
        return std::unexpected{"This plugin doesn't know this version of `engine.dll`."};
    }

    m_shut_down = (ShutDownFn)addresses->shut_down;
    m_allocate  = (AllocateDspFn)addresses->allocate;
    m_release   = (ReleaseDspFn)addresses->release;
    m_process   = (ProcessDspFn)addresses->process;
    m_upsample  = (UpsampleFn)addresses->upsample;

    static auto g_stub_vtable        = make_stub_vtable();
    static auto g_audio_device       = g_stub_vtable.data();
    static auto g_file_system_vtable = []
    {
        auto vtable                    = make_stub_vtable();
        vtable[READ_FILE_VTABLE_INDEX] = (void *)&Engine::read_file;

        return vtable;
    }();

    m_file_system = {.base_vtable = g_stub_vtable.data(), .vtable = g_file_system_vtable.data(), .presets = &m_presets};

    static_assert(offsetof(SpeakerDevice, channel_count) == 16 && offsetof(SpeakerDevice, has_headphones) == 29);

    m_speaker_device.vtable             = g_stub_vtable.data();
    *(void **)addresses->audio_device   = &g_audio_device;
    *(void **)addresses->speaker_device = &m_speaker_device;
    *(void **)addresses->file_system    = &m_file_system;

    m_get_distance_gain   = (GetDistanceGainFn)addresses->get_distance_gain;
    m_get_speaker_volumes = (GetSpeakerVolumesFn)addresses->speaker_volumes;

    // The player looks along X, so their right side is at negative Y.
    auto *listener_right = (float *)addresses->listener_right;
    listener_right[0]    = 0.0f;
    listener_right[1]    = -1.0f;

    // The engine changes console variables when these slots are used, and those don't exist outside the game.
    for (auto &&slot_id : addresses->slot_ids)
    {
        *(std::int32_t *)slot_id = NO_SLOT;
    }

    ActiveRandomScope random_scope{m_random};
    auto              initialize = [&]
    {
        ((InitializeDspFn)addresses->initialize)(true);

        return true;
    };
    if (!run_guarded(initialize))
    {
        m_has_crashed = true;

        return std::unexpected{"This plugin doesn't know this version of `engine.dll`."};
    }

    m_preset_count = *(std::int32_t *)addresses->preset_count;
    if (m_preset_count != expected_count)
    {
        return std::unexpected{std::format("The engine read {} of {} presets.", m_preset_count, expected_count)};
    }

    m_preset_table = *(PresetEntry **)addresses->preset_table;
    std::span entries{m_preset_table, (std::size_t)m_preset_count};
    if (!std::ranges::all_of(
            entries,
            [](auto &&entry)
            { return entry.is_used == 1 && entry.processor_count >= 1 && entry.processor_count <= (std::int32_t)PresetEntry::PROCESSOR_COUNT; }
        ))
    {
        return std::unexpected{"This plugin doesn't know how this `engine.dll` stores presets."};
    }

    // In the game, some presets switch back to the previous one after a second or so. Here they stay until another one is picked.
    for (auto &&entry : entries)
    {
        entry.duration = 0.0f;
    }

    return {};
}

AddableEffect *EnginePreset::find_addition(ProcessorType type) const noexcept
{
    if (additions == nullptr)
    {
        return nullptr;
    }

    auto found = std::ranges::find(*additions, type, &AddableEffect::type);

    return found != additions->end() ? &*found : nullptr;
}

bool EnginePreset::can_add(ProcessorType type) const noexcept
{
    bool has_room = std::ranges::contains(std::span{types}.first(limit), ProcessorType::None);

    return has_room && find_addition(type) != nullptr && !(is_one_of_each && std::ranges::contains(types, type));
}

std::optional<std::size_t> EnginePreset::add(ProcessorType type) noexcept
{
    if (!can_add(type))
    {
        return {};
    }

    auto place               = (std::size_t)(std::ranges::find(types, ProcessorType::None) - types.begin());
    types[place]             = type;
    values.added[place]      = type;
    values.processors[place] = find_addition(type)->values;

    return place;
}

EnginePreset EnginePreset::with(const PresetValues &changed) const noexcept
{
    EnginePreset result{.types = types, .values = changed};
    for (std::size_t i{}; i < types.size(); ++i)
    {
        if (types[i] == ProcessorType::None)
        {
            result.types[i] = changed.added[i];
        }
    }

    return result;
}

bool EnginePreset::is_empty() const noexcept
{
    for (std::size_t i{}; i < types.size(); ++i)
    {
        if (types[i] != ProcessorType::None && !values.is_off[i])
        {
            return false;
        }
    }

    return true;
}

void Engine::set_parameter(std::int32_t preset, std::int32_t processor, std::int32_t parameter, float value) noexcept
{
    m_preset_table[preset].processors[(std::size_t)processor].params[(std::size_t)parameter] = value;
}

EnginePreset Engine::read_preset(std::int32_t preset) const noexcept
{
    auto        &entry = m_preset_table[preset];
    EnginePreset result{};

    // The engine expects a fixed number of effects in presets with branches.
    result.can_reorder = entry.type == SIMPLE_PRESET || entry.type == LINEAR_PRESET;
    result.limit       = result.can_reorder ? PresetEntry::PROCESSOR_COUNT : (std::size_t)entry.processor_count;

    for (std::size_t i{}; i < (std::size_t)entry.processor_count; ++i)
    {
        result.types[i]             = (ProcessorType)entry.processors[i].type;
        result.values.processors[i] = entry.processors[i].params;
    }

    return result;
}

void Engine::write_preset(std::int32_t preset, const EnginePreset &effects) noexcept
{
    auto &entry = m_preset_table[preset];
    auto &order = effects.values.order;
    if (entry.type == SIMPLE_PRESET || entry.type == LINEAR_PRESET)
    {
        // Both kinds sound the same with a single effect.
        entry.type = LINEAR_PRESET;

        // Added effects make it longer. The engine needs at least one.
        entry.processor_count = 1;
        for (std::size_t i{}; i < PresetEntry::PROCESSOR_COUNT; ++i)
        {
            if (effects.types[order[i]] != ProcessorType::None)
            {
                entry.processor_count = (std::int32_t)i + 1;
            }
        }
    }

    for (std::size_t i{}; i < (std::size_t)entry.processor_count; ++i)
    {
        auto  place      = order[i];
        auto &processor  = entry.processors[i];
        processor.type   = (std::int32_t)effects.types[place];
        processor.params = effects.values.processors[place];
        if (!effects.values.is_off[place])
        {
            continue;
        }

        // The ear ringing presets have one branch for the sound and one for the ringing. Letting the sound through both would make it louder.
        if (entry.type != LINEAR_PRESET && effects.types[place] == ProcessorType::Oscillator)
        {
            processor.params[OSCILLATOR_VOLUME] = 0.0f;
        }
        else
        {
            // This lets the sound through. The engine crashes if an effect is missing from a branch, so it has to keep its place.
            processor.type = (std::int32_t)ProcessorType::None;
        }
    }
}

Engine::~Engine()
{
    if (m_library.module() != nullptr)
    {
        ActiveRandomScope random_scope{m_random};
        if (m_shut_down != nullptr && !m_has_crashed)
        {
            m_shut_down(true);
        }

        // Unloading runs engine code too, so it still needs the random numbers.
        m_library = {};
    }
}

bool Engine::read_file(
    void                         *self,
    [[maybe_unused]] const char  *name,
    [[maybe_unused]] const char  *path_id,
    void                         *buffer,
    [[maybe_unused]] std::int32_t max_bytes,
    [[maybe_unused]] std::int32_t start,
    [[maybe_unused]] void        *allocator
)
{
    // The engine passes the address of the second vtable.
    auto &presets         = *((FileSystem *)((std::byte *)self - offsetof(FileSystem, vtable)))->presets;
    *(CUtlMemory *)buffer = {
        .m_pMemory = presets.data(), .m_nAllocationCount = (std::int32_t)presets.size() + 1, .m_nGrowSize = EXTERNAL_BUFFER_MARKER
    };

    return true;
}

std::int32_t Engine::allocate(std::int32_t preset)
{
    ActiveRandomScope random_scope{m_random};

    return m_allocate(preset, 0.0f, 2);
}

void Engine::release(std::int32_t slot)
{
    m_release(slot);
}

void Engine::process(std::int32_t slot, std::span<StereoSample> frames)
{
    ActiveRandomScope random_scope{m_random};
    m_process(slot, frames.data(), nullptr, nullptr, (std::int32_t)frames.size());
}

bool Engine::try_preset(std::int32_t preset, std::span<StereoSample> frames)
{
    constexpr std::size_t BLOCK_SIZE = 512;

    auto play = [&]
    {
        auto slot        = allocate(preset);
        auto second_slot = slot == NO_SLOT ? NO_SLOT : allocate(preset);
        if (second_slot == NO_SLOT)
        {
            return false;
        }

        for (std::size_t i{}; i < frames.size(); i += BLOCK_SIZE)
        {
            process(slot, frames.subspan(i, std::min(BLOCK_SIZE, frames.size() - i)));
        }

        release(second_slot);
        release(slot);

        return true;
    };

    // A crash skips the inner scopes, so this one restores the random generator.
    ActiveRandomScope random_scope{m_random};
    m_has_crashed = !run_guarded(play);

    return !m_has_crashed;
}

void Engine::upsample(std::span<StereoSample> frames, UpsampleMemory &memory)
{
    // The game always uses this filter, which puts the average of its neighbors between two samples.
    constexpr std::int32_t LINEAR_FILTER = 1;
    m_upsample((std::int32_t)(frames.size() / 2), frames.data(), memory.data(), memory.size(), LINEAR_FILTER);
}

float Engine::room_level(std::int32_t preset, const SoundPosition &position) const noexcept
{
    auto &entry = m_preset_table[preset];
    auto  level = std::lerp(entry.mix_min, entry.mix_max, std::min(position.distance / FURTHEST_MIX_DISTANCE, 1.0f));

    // The game cuts the loudness down to a whole number first.
    return std::floor(position.decibels) <= entry.db_min ? level * entry.db_mixdrop : level;
}

StereoVolume Engine::volume_at(const SoundPosition &position)
{
    // The game turns a sound's loudness into this before it asks for the gain.
    auto multiplier = to_linear(REFERENCE_DECIBELS - position.decibels) / REFERENCE_DISTANCE;
    auto gain       = m_get_distance_gain(1.0f, multiplier, position.distance);

    constexpr std::int32_t FULL_VOLUME = 255;

    auto                 radians = position.degrees * std::numbers::pi_v<float> / 180.0f;
    std::array           direction{std::cos(radians), -std::sin(radians), 0.0f};
    std::array<float, 6> volumes{};
    m_speaker_device.has_headphones = position.has_headphones;
    m_get_speaker_volumes(volumes.data(), FULL_VOLUME, direction.data(), gain, 0.0f, 0);

    return {.left = volumes[0] / FULL_VOLUME, .right = volumes[1] / FULL_VOLUME};
}

} // namespace source_dsp
