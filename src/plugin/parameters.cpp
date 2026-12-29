#include "parameters.hpp"

#include "effect/catalog.hpp"
#include "effect/effect_order.hpp"
#include "effect/preset_values.hpp"
#include "effect/presets.hpp"
#include "engine/engine.hpp"

#include <base/source/fstreamer.h>
#include <pluginterfaces/base/fplatform.h>
#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/vst/ivstmessage.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

using namespace Steinberg;

namespace source_dsp
{

namespace
{

// Older versions started with the first value, which is never this high.
constexpr int64 STATE_MARKER = 0x7FFF534453500001;

constexpr int32 NO_GAME = -1;

// Older versions saved the presets that come with the engine as Team Fortress 2's.
auto find_game(int32 game, std::uint64_t fingerprint) noexcept
{
    bool is_moved =
        game == (int32)PresetGame::TeamFortress2
        && std::ranges::any_of(KNOWN_PRESETS, [&](auto &&preset) { return preset.game == PresetGame::Source && preset.fingerprint == fingerprint; });

    return is_moved ? PresetGame::Source : (PresetGame)game;
}

} // namespace

ParameterValues default_values() noexcept
{
    ParameterValues values{};
    for (std::size_t i{}; i < PARAMETER_COUNT; ++i)
    {
        values[i] = to_normalized(i, PARAMETER_RANGES[i].initial);
    }

    return values;
}

EffectOrder effect_order(std::span<const double, EFFECT_STEP_COUNT> places)
{
    // Automation can put two effects in the same place. Those keep their default order.
    auto find_place = [&](EffectStep step) noexcept
    { return std::pair{std::lround(to_plain(Parameter::QualityPlace + (std::size_t)step, places[(std::size_t)step])), step}; };

    auto order = DEFAULT_EFFECT_ORDER;
    std::ranges::sort(order, {}, find_place);

    return order;
}

std::optional<PluginState> read_state(IBStream *stream)
{
    IBStreamer  streamer{stream, kLittleEndian};
    PluginState state{.values = default_values()};
    auto        start = streamer.tell();
    int64       marker{};
    int32       count  = PARAMETER_COUNT;
    bool        is_old = !streamer.readInt64(marker) || marker != STATE_MARKER;
    if (is_old)
    {
        streamer.seek(start, kSeekSet);
    }
    else if (!streamer.readInt32(count))
    {
        return {};
    }

    for (int32 i{}; i < count; ++i)
    {
        double value{};
        if (!streamer.readDouble(value))
        {
            if (is_old && i > 0)
            {
                return state;
            }

            return {};
        }

        // A newer version can have more values. A broken one keeps its default.
        if (i < (int32)PARAMETER_COUNT && std::isfinite(value))
        {
            state.values[(std::size_t)i] = std::clamp(i == Parameter::PresetIndex ? to_normalized((std::size_t)i, value) : value, 0.0, 1.0);
        }
    }

    int32                  game = NO_GAME;
    uint64                 fingerprint{};
    std::array<char8, 128> name{};
    if (!is_old && streamer.readInt32(game) && game >= 0 && game < (int32)PRESET_GAME_COUNT && streamer.readInt64u(fingerprint))
    {
        streamer.readString8(name.data(), name.size());
        state.preset = PresetIdentity{.game = find_game(game, fingerprint), .name = name.data(), .fingerprint = fingerprint};
    }

    int32 edit_count{};
    if (is_old || !streamer.readInt32(edit_count))
    {
        return state;
    }

    for (int32 i{}; i < edit_count; ++i)
    {
        PresetEdit edit{};
        int32      processor_count{};
        if (!streamer.readInt32(game)
            || !streamer.readInt64u(edit.fingerprint)
            || !streamer.readInt32(processor_count)
            || game < 0
            || game >= (int32)PRESET_GAME_COUNT)
        {
            return state;
        }

        edit.game = find_game(game, edit.fingerprint);
        for (int32 j{}; j < processor_count; ++j)
        {
            ProcessorValues values{};
            bool            is_off{};
            if (!streamer.readFloatArray(values.data(), values.size()) || !streamer.readBool(is_off))
            {
                return state;
            }

            // A newer version can have more effects.
            if (j < (int32)MAX_PROCESSOR_COUNT)
            {
                edit.values.processors[(std::size_t)j] = values;
                edit.values.is_off[(std::size_t)j]     = is_off;
            }
        }

        state.edits.emplace_back(edit);
    }

    // Older versions don't have this part.
    for (auto &&edit : state.edits)
    {
        int32 added_count{};
        if (!streamer.readInt32(added_count))
        {
            return state;
        }

        for (int32 i{}; i < added_count; ++i)
        {
            int32 type{};
            int32 place{};
            if (!streamer.readInt32(type) || !streamer.readInt32(place))
            {
                return state;
            }

            if (i < (int32)MAX_PROCESSOR_COUNT)
            {
                edit.values.added[(std::size_t)i] = (ProcessorType)type;
                if (place >= 0 && place < (int32)MAX_PROCESSOR_COUNT)
                {
                    edit.values.order[(std::size_t)i] = (std::uint8_t)place;
                }
            }
        }
    }

    return state;
}

bool write_state(IBStream *stream, const PluginState &state)
{
    IBStreamer streamer{stream, kLittleEndian};
    if (!streamer.writeInt64(STATE_MARKER) || !streamer.writeInt32(PARAMETER_COUNT))
    {
        return false;
    }

    // The number of slots can change, so the preset is saved as its slot. The rest go from 0 to 1.
    for (std::size_t i{}; i < PARAMETER_COUNT; ++i)
    {
        if (!streamer.writeDouble(i == Parameter::PresetIndex ? to_plain(i, state.values[i]) : state.values[i]))
        {
            return false;
        }
    }

    if (!state.preset)
    {
        if (!streamer.writeInt32(NO_GAME))
        {
            return false;
        }
    }
    else
    {
        if (!streamer.writeInt32((int32)state.preset->game)
            || !streamer.writeInt64u(state.preset->fingerprint)
            || streamer.writeString8(state.preset->name.c_str(), true) <= 0)
        {
            return false;
        }
    }

    if (!streamer.writeInt32((int32)state.edits.size()))
    {
        return false;
    }

    bool has_values = std::ranges::all_of(
        state.edits,
        [&](const PresetEdit &edit)
        {
            if (!streamer.writeInt32((int32)edit.game) || !streamer.writeInt64u(edit.fingerprint) || !streamer.writeInt32((int32)MAX_PROCESSOR_COUNT))
            {
                return false;
            }

            for (std::size_t i{}; i < MAX_PROCESSOR_COUNT; ++i)
            {
                auto &values = edit.values.processors[i];
                if (!streamer.writeFloatArray(values.data(), values.size()) || !streamer.writeBool(edit.values.is_off[i]))
                {
                    return false;
                }
            }

            return true;
        }
    );

    // This comes last, because older versions stop reading here.
    return has_values
        && std::ranges::all_of(
               state.edits,
               [&](const PresetEdit &edit)
               {
                   if (!streamer.writeInt32(MAX_PROCESSOR_COUNT))
                   {
                       return false;
                   }

                   for (std::size_t i{}; i < MAX_PROCESSOR_COUNT; ++i)
                   {
                       if (!streamer.writeInt32((int32)edit.values.added[i]) || !streamer.writeInt32(edit.values.order[i]))
                       {
                           return false;
                       }
                   }

                   return true;
               }
        );
}

std::optional<PresetChange> read_preset_message(Vst::IMessage *message)
{
    if (message == nullptr || std::string_view{message->getMessageID()} != PRESET_MESSAGE)
    {
        return {};
    }

    PresetChange change{};
    int64        slot{};
    const void  *data{};
    uint32       size{};
    auto        *attributes = message->getAttributes();
    if (attributes->getInt(PRESET_SLOT_ATTRIBUTE, slot) != kResultTrue
        || attributes->getBinary(PRESET_VALUES_ATTRIBUTE, data, size) != kResultTrue
        || slot < 0
        || slot >= (int64)PRESET_SLOT_COUNT
        || size != sizeof(change.values))
    {
        return {};
    }

    change.slot = (std::size_t)slot;
    std::memcpy(&change.values, data, size);

    return change;
}

void write_preset_message(Vst::IMessage *message, const PresetChange &change)
{
    message->setMessageID(PRESET_MESSAGE);
    message->getAttributes()->setInt(PRESET_SLOT_ATTRIBUTE, (int64)change.slot);
    message->getAttributes()->setBinary(PRESET_VALUES_ATTRIBUTE, &change.values, sizeof(change.values));
}

std::string select_saved_preset(PluginState &state, const Catalog &catalog)
{
    if (!state.preset)
    {
        return {};
    }

    auto found                           = catalog.find(state.preset.value());
    state.values[Parameter::PresetIndex] = to_normalized(Parameter::PresetIndex, (double)found.slot);

    return std::move(found.message);
}

} // namespace source_dsp
