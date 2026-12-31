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
    std::byte               *slots{};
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

    // This function switches a slot to another preset.
    auto switching         = decode_references(find_function_start(preset_failures.front()));
    addresses.preset_count = find_target(switching, ReferenceKind::Compare);
    addresses.slots        = find_target(switching, ReferenceKind::Address);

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
        addresses.slots,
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

// Returns the delay lines of a playing effect. The ones it doesn't have or use are null.
auto find_delay_lines(const ProcessorEntry &processor) noexcept
{
    std::array<DelayLine *, MAX_DELAY_LINES> lines{};
    if (processor.state == nullptr)
    {
        return lines;
    }

    switch ((ProcessorType)processor.type)
    {
    case ProcessorType::Delay:
    {
        lines[0] = (DelayLine *)processor.state;

        break;
    }

    case ProcessorType::Reverb:
    {
        std::ranges::copy(((ReverbState *)processor.state)->lines, lines.begin());

        break;
    }

    // This one has a modulated delay inside of it.
    case ProcessorType::Chorus:
    {
        auto *delay = ((ChorusState *)processor.state)->delay;
        lines[0]    = delay != nullptr ? delay->line : nullptr;

        break;
    }

    case ProcessorType::Pitch:
    {
        std::ranges::copy(((PitchState *)processor.state)->lines, lines.begin());

        break;
    }

    case ProcessorType::ModulatedDelay:
    {
        lines[0] = ((ModulatedDelayState *)processor.state)->line;

        break;
    }

    case ProcessorType::Diffusor:
    {
        lines = ((DiffusorState *)processor.state)->lines;

        break;
    }

    default: break;
    }

    return lines;
}

// Returns the part of an effect that moves its delay, or null if it doesn't have one.
ModulatedDelayState *find_movement(const ProcessorEntry &processor) noexcept
{
    switch ((ProcessorType)processor.type)
    {
    case ProcessorType::Chorus:         return processor.state != nullptr ? ((ChorusState *)processor.state)->delay : nullptr;
    case ProcessorType::ModulatedDelay: return (ModulatedDelayState *)processor.state;
    default:                            return nullptr;
    }
}

bool is_known_oscillator(const OscillatorState *oscillator) noexcept
{
    return oscillator != nullptr
        && oscillator->wave != nullptr
        && oscillator->length > 0
        && oscillator->position >= 0
        && oscillator->position < oscillator->length;
}

bool has_known_movement(const ProcessorEntry &processor) noexcept
{
    if ((ProcessorType)processor.type == ProcessorType::Chorus && !is_known_oscillator(((ChorusState *)processor.state)->oscillator))
    {
        return false;
    }

    auto *movement = find_movement(processor);
    if (movement == nullptr)
    {
        return true;
    }

    auto *line     = movement->line;
    auto  is_delay = [&](std::int32_t delay) noexcept { return delay >= 0 && delay <= line->length; };

    return line != nullptr
        && is_delay(line->old_delay)
        && is_delay(line->delay)
        && line->delay_mix >= 0
        && line->delay_mix <= 4096
        && movement->countdown >= 0
        && movement->countdown <= movement->interval;
}

// Returns whether a playing effect looks like the structs say, so copying its sound can't touch anything else.
bool is_known_processor(const ProcessorEntry &processor) noexcept
{
    auto lines = find_delay_lines(processor);
    switch ((ProcessorType)processor.type)
    {
    case ProcessorType::Delay:
    case ProcessorType::Reverb:
    case ProcessorType::Chorus:
    case ProcessorType::ModulatedDelay:
    case ProcessorType::Diffusor:
    {
        if (lines[0] == nullptr)
        {
            return false;
        }

        break;
    }

    case ProcessorType::Pitch:
    {
        auto *pitch = (PitchState *)processor.state;
        if (lines[0] == nullptr || lines[1] == nullptr || pitch->input != lines[0]->samples || pitch->output != lines[1]->samples)
        {
            return false;
        }

        if (pitch->input_length != lines[0]->length || pitch->output_length <= 0 || pitch->output_length > lines[1]->length)
        {
            return false;
        }

        if (pitch->input_position < 0 || pitch->input_position >= pitch->input_length)
        {
            return false;
        }

        break;
    }

    case ProcessorType::Oscillator: return is_known_oscillator((OscillatorState *)processor.state);
    case ProcessorType::Filter:     return processor.state != nullptr;

    default: return true;
    }

    if (!has_known_movement(processor))
    {
        return false;
    }

    return std::ranges::all_of(
        lines,
        [](auto &&line)
        {
            return line == nullptr
                || (line->samples != nullptr
                    && line->length > 0
                    && line->position >= line->samples
                    && line->position <= line->samples + line->length);
        }
    );
}

void copy_filter(const FilterState *from, FilterState *to, float volume, float amount = 1.0f) noexcept
{
    if (from == nullptr || to == nullptr)
    {
        return;
    }

    // How loud a filter stores its samples depends on `feedback`, so they need to change with it or the sound would jump.
    constexpr auto ONE = 4096.0f;

    auto level = std::max(ONE + (float)to->feedback, 1.0f);
    auto gain  = volume * (ONE + (float)from->feedback) / level;
    for (std::size_t i{}; i < from->samples.size(); ++i)
    {
        to->samples[i] = (std::int32_t)std::lerp((float)to->samples[i], (float)from->samples[i] * gain, amount);
    }

    for (std::size_t i{}; i < from->next.size(); ++i)
    {
        copy_filter(from->next[i], to->next[i], volume, amount);
    }
}

// `age` is how many samples ago it came in.
auto *find_sample(const DelayLine &line, std::int32_t age) noexcept
{
    return line.samples + ((std::int32_t)(line.position - line.samples) + 1 + age) % (line.length + 1);
}

// Fits everything in a line into one with another length. That changes its pitch, but nothing gets cut off.
void stretch_delay_line(const DelayLine &from, DelayLine &to, float volume) noexcept
{
    auto old_start = (std::int32_t)(from.position - from.samples) + 1;
    auto new_start = (std::int32_t)(to.position - to.samples) + 1;
    auto sample_at = [&](std::int32_t age) noexcept { return (float)from.samples[(old_start + age) % (from.length + 1)]; };
    auto speed     = (float)(from.length - 1) / (float)std::max(to.length - 1, 1);
    for (std::int32_t age{}; age < to.length; ++age)
    {
        auto old_age = (float)age * speed;
        auto whole   = std::min((std::int32_t)old_age, from.length - 1);
        auto next    = std::min(whole + 1, from.length - 1);
        to.samples[(new_start + age) % (to.length + 1)] =
            (std::int32_t)(std::lerp(sample_at(whole), sample_at(next), old_age - (float)whole) * volume);
    }
}

// Copies a line so its echoes keep their timing and pitch. If the new line is shorter, what doesn't fit gets mixed into its start, so no echo gets
// lost.
void copy_samples(const DelayLine &from, DelayLine &to, float volume, bool is_diffusor) noexcept
{
    if (from.length <= 0 || to.length <= 0)
    {
        return;
    }

    if (from.length == to.length && volume == 1.0f)
    {
        std::copy_n(from.samples, from.length + 1, to.samples);
        to.position = to.samples + (from.position - from.samples);

        return;
    }

    // The sound goes through all of a diffusor's lines in a row, so cutting each of them like below would add up to a click.
    if (is_diffusor && from.length != to.length)
    {
        stretch_delay_line(from, to, volume);

        return;
    }

    // It could have played some sound already.
    std::fill_n(to.samples, to.length + 1, 0);

    // Cutting off a sound in the middle would click, so it fades there.
    constexpr std::int32_t FADE_FRAMES = 64;

    // This goes from the newest sample to the oldest, in pieces that don't wrap around in either line.
    auto old_start = (std::int32_t)(from.position - from.samples) + 1;
    auto new_start = (std::int32_t)(to.position - to.samples) + 1;
    auto fade_end  = from.length - 1;
    for (std::int32_t age{}; age < from.length;)
    {
        auto part_age  = age % to.length;
        auto old_place = (old_start + age) % (from.length + 1);
        auto new_place = (new_start + part_age) % (to.length + 1);
        auto count     = std::min({from.length - age, from.length + 1 - old_place, to.length + 1 - new_place, to.length - part_age});

        bool is_fading_in  = age >= to.length && part_age < FADE_FRAMES;
        bool is_fading_out = from.length != to.length && age >= fade_end - FADE_FRAMES;
        if (is_fading_in)
        {
            count = std::min(count, FADE_FRAMES - part_age);
        }

        if (from.length != to.length && !is_fading_out)
        {
            count = std::min(count, fade_end - FADE_FRAMES - age);
        }

        auto *old_samples = from.samples + old_place;
        auto *new_samples = to.samples + new_place;
        if (is_fading_in || is_fading_out)
        {
            for (std::int32_t i{}; i < count; ++i)
            {
                auto fade       = std::min({FADE_FRAMES, fade_end - age - i, is_fading_in ? part_age + i : FADE_FRAMES});
                new_samples[i] += (std::int32_t)((float)old_samples[i] * volume * (float)fade / (float)FADE_FRAMES);
            }
        }
        else
        {
            for (std::int32_t i{}; i < count; ++i)
            {
                new_samples[i] += (std::int32_t)((float)old_samples[i] * volume);
            }
        }

        age += count;
    }

    if (to.length >= from.length)
    {
        return;
    }

    // In a shorter line, many echoes of a loud sound can end up on top of each other. Together, they shouldn't be louder than before.
    auto find_peak = [](const DelayLine &line) noexcept
    {
        std::int32_t peak{};
        for (auto &&sample : std::span{line.samples, (std::size_t)line.length + 1})
        {
            peak = std::max(peak, std::abs(sample));
        }

        return (float)peak;
    };

    auto old_peak = find_peak(from) * volume;
    auto new_peak = find_peak(to);
    if (new_peak <= old_peak)
    {
        return;
    }

    // Only where they are, and it fades there as well. Otherwise, the next sound would be louder than the one before it, with a click in between.
    auto mixed_length = from.length - to.length;
    for (std::int32_t age{}; age < std::min(mixed_length, to.length); ++age)
    {
        auto  amount = std::min((float)std::min(age, mixed_length - age) / (float)FADE_FRAMES, 1.0f);
        auto &sample = to.samples[(new_start + age) % (to.length + 1)];
        sample       = (std::int32_t)((float)sample * std::lerp(1.0f, old_peak / new_peak, amount));
    }
}

// The same, but for a line that has replayed the newest sound already. What it plays next and what comes in next only fit to that sound, or there's a
// click. So the replay stays in those places, and the old echoes fade in around them.
void add_old_echoes(const DelayLine &from, DelayLine &to, float volume) noexcept
{
    if (from.length <= 0 || to.length <= 0)
    {
        return;
    }

    constexpr std::int32_t MOST_FADE_FRAMES = 512;
    struct Part
    {
        std::int32_t                                   place{};
        std::array<std::int32_t, MOST_FADE_FRAMES * 2> samples{};
    };

    // Lines with a moving delay play from two places before their end. In other lines, at least one of these is the end.
    auto                last  = to.length - 1;
    auto                count = std::min(MOST_FADE_FRAMES, to.length / 4);
    std::array<Part, 3> parts{};
    parts[1].place = std::min(std::max(to.old_delay - 1, 0), last);
    parts[2].place = std::min(std::max(to.delay - 1, 0), last);

    // Goes through the samples around each place. `visit` gets the part's copy of a sample, the sample itself and how far it is from that place.
    auto for_each_sample = [&](auto &&visit) noexcept
    {
        for (std::size_t i{}; i < parts.size(); ++i)
        {
            auto &part = parts[i];
            if (i == 2 && part.place == parts[1].place)
            {
                break;
            }

            for (auto age = std::max(part.place - count, 0); age < std::min(part.place + count, to.length); ++age)
            {
                visit(part.samples[(std::size_t)(age - part.place + count)], *find_sample(to, age), std::abs(age - part.place));
            }
        }
    };

    float replayed_energy{};
    for_each_sample(
        [&](std::int32_t &replayed, std::int32_t sample, std::int32_t) noexcept
        {
            replayed         = sample;
            replayed_energy += (float)sample * (float)sample;
        }
    );

    copy_samples(from, to, volume, false);

    float energy{};
    for_each_sample([&](std::int32_t, std::int32_t sample, std::int32_t) noexcept { energy += (float)sample * (float)sample; });

    // Echoes from before the replay would lose a part each time a slider moves, so they fade in faster if the replay is much quieter.
    constexpr auto         QUIET_LEVEL        = 0.25f;
    constexpr std::int32_t FEWEST_FADE_FRAMES = 64;

    auto quiet_energy = energy * QUIET_LEVEL * QUIET_LEVEL;
    auto speed        = quiet_energy > replayed_energy ? std::sqrt(replayed_energy / quiet_energy) : 1.0f;
    auto fade_count   = std::max((std::int32_t)((float)count * speed), std::min(FEWEST_FADE_FRAMES, count));
    for_each_sample(
        [&](std::int32_t replayed, std::int32_t &sample, std::int32_t distance) noexcept
        {
            auto amount = std::min((float)distance / (float)fade_count, 1.0f);
            sample      = (std::int32_t)std::lerp((float)replayed, (float)sample, amount);
        }
    );
}

void copy_oscillator(const OscillatorState &from, OscillatorState &to) noexcept
{
    if (from.length == to.length)
    {
        to.fraction = from.fraction;
        to.position = from.position;
    }
}

// Goes on where the old one was, so its delay keeps moving while its settings change.
void copy_movement(const ModulatedDelayState &from, ModulatedDelayState &to) noexcept
{
    auto &old_line = *from.line;
    auto &new_line = *to.line;
    if (old_line.length <= 0 || new_line.length <= 0)
    {
        return;
    }

    auto scale = [&](std::int32_t delay) noexcept { return (std::int32_t)((std::int64_t)delay * new_line.length / old_line.length); };

    new_line.old_delay = scale(old_line.old_delay);
    new_line.delay     = scale(old_line.delay);
    new_line.delay_mix = old_line.delay_mix;
    to.is_moving       = from.is_moving;
    to.progress        = from.progress;
    if (from.interval > 0)
    {
        to.countdown = (std::int32_t)((std::int64_t)from.countdown * to.interval / from.interval);
    }
}

// Goes on where the old one was. Its new speed starts with the next copy it makes.
void copy_pitch(const PitchState &from, PitchState &to, float volume) noexcept
{
    if (from.output_length <= 0 || to.output_length <= 0)
    {
        return;
    }

    // The newest input comes right before the position.
    auto count = std::min(from.input_position, to.input_length - 1);
    for (std::int32_t i{}; i < count; ++i)
    {
        to.input[i] = (std::int32_t)((float)from.input[from.input_position - count + i] * volume);
    }

    // A different speed needs a copy with a different length.
    auto step = (float)from.output_length / (float)to.output_length;
    for (std::int32_t i{}; i < to.output_length; ++i)
    {
        auto place   = (float)i * step;
        auto whole   = std::min((std::int32_t)place, from.output_length - 1);
        auto next    = std::min(whole + 1, from.output_length - 1);
        to.output[i] = (std::int32_t)(std::lerp((float)from.output[whole], (float)from.output[next], place - (float)whole) * volume);
    }

    auto output_place  = (std::int64_t)count * to.speed;
    to.input_position  = count;
    to.output_position = std::min((std::int32_t)(output_place / PitchState::ONE), to.output_length - 1);
    to.output_fraction = (std::int32_t)(output_place % PitchState::ONE);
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

    m_slots            = (DspSlot *)addresses->slots;
    m_preset_table     = *(PresetEntry **)addresses->preset_table;
    auto prepare_table = [&]
    {
        std::span entries{m_preset_table, (std::size_t)m_preset_count};
        bool      is_known = std::ranges::all_of(
            entries,
            [](auto &&entry)
            { return entry.is_used == 1 && entry.processor_count >= 1 && entry.processor_count <= (std::int32_t)PresetEntry::PROCESSOR_COUNT; }
        );
        if (!is_known)
        {
            return false;
        }

        // In the game, some presets switch back to the previous one after a second or so. Here they stay until another one is picked.
        for (auto &&entry : entries)
        {
            entry.duration = 0.0f;
        }

        return true;
    };

    // An unknown engine could have anything in place of the table's address.
    if (!run_guarded(prepare_table))
    {
        return std::unexpected{"This plugin doesn't know how this `engine.dll` stores presets."};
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

std::optional<std::size_t> EnginePreset::add(ProcessorType type, std::size_t wanted_place) noexcept
{
    if (!can_add(type))
    {
        return {};
    }

    bool is_free             = wanted_place < limit && types[wanted_place] == ProcessorType::None;
    auto place               = is_free ? wanted_place : (std::size_t)(std::ranges::find(types, ProcessorType::None) - types.begin());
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

    auto slot = m_allocate(preset, 0.0f, 2);

    // The engine can run out after the first channel. It still returns the slot then, but crashes when it plays.
    if (slot != NO_SLOT && std::ranges::contains(m_slots[slot].presets | std::views::take(2), nullptr))
    {
        release(slot);

        return NO_SLOT;
    }

    return slot;
}

void Engine::release(std::int32_t slot)
{
    m_release(slot);
}

bool Engine::knows_slots()
{
    bool is_known = true;
    auto check    = [&]
    {
        std::vector<std::int32_t> known_types{};
        for (std::int32_t preset{}; preset < m_preset_count && is_known; ++preset)
        {
            // One preset with each type of effect is enough.
            auto &entry      = m_preset_table[preset];
            auto  processors = std::span{entry.processors}.first((std::size_t)entry.processor_count);
            if (std::ranges::all_of(processors, [&](auto &&processor) { return std::ranges::contains(known_types, processor.type); }))
            {
                continue;
            }

            auto slot = allocate(preset);
            if (slot == NO_SLOT)
            {
                is_known = false;

                break;
            }

            auto &playing = m_slots[slot];
            is_known      = playing.channel_count == 2;
            for (std::size_t channel{}; channel < 2 && is_known; ++channel)
            {
                auto *copy = playing.presets[channel];
                is_known   = copy != nullptr && copy->processor_count == entry.processor_count;
                for (std::size_t i{}; i < processors.size() && is_known; ++i)
                {
                    is_known = copy->processors[i].type == processors[i].type && is_known_processor(copy->processors[i]);
                    known_types.emplace_back(processors[i].type);
                }
            }

            release(slot);
        }

        return true;
    };

    // A crash skips the inner scopes, so this one restores the random generator.
    ActiveRandomScope random_scope{m_random};
    if (!run_guarded(check))
    {
        m_has_crashed = true;

        return false;
    }

    restart_random();

    return is_known;
}

bool Engine::fits_exactly(std::int32_t old_slot, std::int32_t new_slot, const ProcessorOrder &sources) const noexcept
{
    if (old_slot == NO_SLOT || new_slot == NO_SLOT)
    {
        return false;
    }

    // Both channels have the same effects.
    auto *old_preset = m_slots[old_slot].presets[0];
    auto *new_preset = m_slots[new_slot].presets[0];
    if (old_preset == nullptr || new_preset == nullptr || old_preset->processor_count != new_preset->processor_count)
    {
        return false;
    }

    for (std::size_t i{}; i < (std::size_t)new_preset->processor_count; ++i)
    {
        // In another order, the echoes would get another sound.
        auto &old_processor = old_preset->processors[i];
        auto &new_processor = new_preset->processors[i];
        if (sources[i] != i || old_processor.type != new_processor.type || old_processor.state == nullptr || new_processor.state == nullptr)
        {
            return false;
        }

        constexpr std::size_t DIFFUSOR_SIZE = 0;
        auto                  type          = (ProcessorType)new_processor.type;

        // The others either move by themselves or click with this. A changed reverb clicks too.
        bool is_known =
            type == ProcessorType::Filter
            || (type == ProcessorType::Diffusor && old_processor.params[DIFFUSOR_SIZE] == new_processor.params[DIFFUSOR_SIZE])
            || (type == ProcessorType::Reverb && new_processor.params[REVERB_WOBBLE] == 0.0f && old_processor.params == new_processor.params);
        if (!is_known)
        {
            return false;
        }

        auto is_same = [](auto *old_line, auto *new_line) noexcept
        { return old_line == nullptr || new_line == nullptr ? old_line == new_line : old_line->length == new_line->length; };
        if (!std::ranges::equal(find_delay_lines(old_processor), find_delay_lines(new_processor), is_same))
        {
            return false;
        }
    }

    return true;
}

void Engine::fade_sound(std::int32_t old_slot, std::int32_t new_slot, float volume, std::int32_t frame_count, float start, float end) noexcept
{
    // Both slots get the same sound, so they also go on from the same one in the next block.
    auto fade_filter = [&](FilterState *from, FilterState *to) noexcept
    {
        copy_filter(from, to, volume, 1.0f - end);
        copy_filter(to, from, 1.0f / volume);
    };

    auto &from = m_slots[old_slot];
    auto &to   = m_slots[new_slot];
    for (std::size_t channel{}; channel < (std::size_t)std::min(from.channel_count, to.channel_count); ++channel)
    {
        auto *old_preset = from.presets[channel];
        auto *new_preset = to.presets[channel];
        for (std::size_t i{}; i < (std::size_t)new_preset->processor_count; ++i)
        {
            auto &old_processor = old_preset->processors[i];
            auto &new_processor = new_preset->processors[i];
            if ((ProcessorType)new_processor.type == ProcessorType::Filter)
            {
                fade_filter((FilterState *)old_processor.state, (FilterState *)new_processor.state);

                continue;
            }

            auto old_lines = find_delay_lines(old_processor);
            auto new_lines = find_delay_lines(new_processor);
            for (std::size_t j{}; j < new_lines.size(); ++j)
            {
                auto *old_line = old_lines[j];
                auto *new_line = new_lines[j];
                if (old_line == nullptr || new_line == nullptr)
                {
                    continue;
                }

                for (std::int32_t age{}; age < std::min(frame_count, new_line->length); ++age)
                {
                    auto  amount     = std::lerp(end, start, (float)age / (float)frame_count);
                    auto &old_sample = *find_sample(*old_line, age);
                    auto &new_sample = *find_sample(*new_line, age);
                    auto  sample     = std::lerp((float)old_sample * volume, (float)new_sample, amount);
                    old_sample       = (std::int32_t)(sample / volume);
                    new_sample       = (std::int32_t)sample;
                }

                fade_filter(old_line->filter, new_line->filter);
            }
        }
    }
}

bool Engine::copy_sound(std::int32_t old_slot, std::int32_t new_slot, const ProcessorOrder &sources, float volume, bool has_replayed) noexcept
{
    if (old_slot == NO_SLOT || new_slot == NO_SLOT)
    {
        return false;
    }

    auto &from       = m_slots[old_slot];
    auto &to         = m_slots[new_slot];
    auto *playing    = from.presets[0];
    auto  has_echoes = [&](const ProcessorEntry &processor) noexcept
    {
        auto type = (ProcessorType)processor.type;

        // An oscillator has no sound to replay, but it would start its wave over.
        if (type == ProcessorType::Oscillator && playing->processor_count == 1)
        {
            return true;
        }

        return type != ProcessorType::Diffusor && type != ProcessorType::Pitch && find_delay_lines(processor)[0] != nullptr;
    };
    if (playing == nullptr || std::ranges::none_of(playing->processors | std::views::take(playing->processor_count), has_echoes))
    {
        return false;
    }

    bool has_copied{};
    for (std::size_t channel{}; channel < (std::size_t)std::min(from.channel_count, to.channel_count); ++channel)
    {
        auto *old_preset = from.presets[channel];
        auto *new_preset = to.presets[channel];
        if (old_preset == nullptr || new_preset == nullptr)
        {
            continue;
        }

        for (std::size_t i{}; i < (std::size_t)new_preset->processor_count; ++i)
        {
            if (sources[i] >= old_preset->processor_count)
            {
                continue;
            }

            auto &old_processor = old_preset->processors[sources[i]];
            auto &new_processor = new_preset->processors[i];
            if (old_processor.type != new_processor.type || old_processor.state == nullptr || new_processor.state == nullptr)
            {
                continue;
            }

            // These only remember the newest sound, and a replay has that already.
            auto type = (ProcessorType)new_processor.type;
            if (has_replayed && (type == ProcessorType::Filter || type == ProcessorType::Pitch || type == ProcessorType::Diffusor))
            {
                continue;
            }

            if (type == ProcessorType::Filter)
            {
                copy_filter((FilterState *)old_processor.state, (FilterState *)new_processor.state, volume);

                continue;
            }

            if (type == ProcessorType::Pitch)
            {
                copy_pitch(*(PitchState *)old_processor.state, *(PitchState *)new_processor.state, volume);

                continue;
            }

            if (type == ProcessorType::Oscillator)
            {
                copy_oscillator(*(OscillatorState *)old_processor.state, *(OscillatorState *)new_processor.state);
                has_copied = true;

                continue;
            }

            bool is_diffusor = type == ProcessorType::Diffusor;
            auto old_lines   = find_delay_lines(old_processor);
            auto new_lines   = find_delay_lines(new_processor);
            for (std::size_t j{}; j < old_lines.size(); ++j)
            {
                if (old_lines[j] == nullptr || new_lines[j] == nullptr)
                {
                    continue;
                }

                has_copied = true;
                if (has_replayed)
                {
                    add_old_echoes(*old_lines[j], *new_lines[j], volume);
                }
                else
                {
                    copy_filter(old_lines[j]->filter, new_lines[j]->filter, volume);
                    copy_samples(*old_lines[j], *new_lines[j], volume, is_diffusor);
                }
            }

            // The effects after it have replayed another part of the movement, so changing it would click there.
            if (has_replayed && new_preset->processor_count > 1)
            {
                continue;
            }

            auto *old_movement = find_movement(old_processor);
            auto *new_movement = find_movement(new_processor);
            if (old_movement != nullptr && new_movement != nullptr)
            {
                copy_movement(*old_movement, *new_movement);
            }

            if (type == ProcessorType::Chorus)
            {
                copy_oscillator(*((ChorusState *)old_processor.state)->oscillator, *((ChorusState *)new_processor.state)->oscillator);
            }
        }
    }

    return has_copied;
}

void Engine::process(std::int32_t slot, std::span<StereoSample> frames)
{
    ActiveRandomScope random_scope{m_random};
    m_process(slot, frames.data(), nullptr, nullptr, (std::int32_t)frames.size());
}

bool Engine::try_preset(std::int32_t preset, std::span<StereoSample> frames)
{
    constexpr std::size_t BLOCK_SIZE = 512;

    // Not fitting isn't a crash, so the engine can still shut down normally then.
    bool works{};
    auto play = [&]
    {
        auto slot = allocate(preset);
        if (slot == NO_SLOT)
        {
            return true;
        }

        auto second_slot = allocate(preset);
        if (second_slot == NO_SLOT)
        {
            release(slot);

            return true;
        }

        for (std::size_t i{}; i < frames.size(); i += BLOCK_SIZE)
        {
            process(slot, frames.subspan(i, std::min(BLOCK_SIZE, frames.size() - i)));
        }

        release(second_slot);
        release(slot);
        works = true;

        return true;
    };

    // A crash skips the inner scopes, so this one restores the random generator.
    ActiveRandomScope random_scope{m_random};
    m_has_crashed = !run_guarded(play);

    return works;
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
    auto                   radians     = position.degrees * std::numbers::pi_v<float> / 180.0f;
    std::array             direction{std::cos(radians), -std::sin(radians), 0.0f};
    std::array<float, 6>   volumes{};
    m_speaker_device.has_headphones = position.has_headphones;
    m_get_speaker_volumes(volumes.data(), FULL_VOLUME, direction.data(), gain, 0.0f, 0);

    return {.left = volumes[0] / FULL_VOLUME, .right = volumes[1] / FULL_VOLUME};
}

} // namespace source_dsp
