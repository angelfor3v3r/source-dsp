#include "room_code.hpp"

#include "goldsrc_helper/goldsrc_types.hpp"
#include "goldsrc_helper/protocol.hpp"
#include "pe_image.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace source_dsp
{

namespace
{

// The game keeps a pointer to the name of a console variable, one to the default, some flags and then the value.
constexpr std::uint32_t DEFAULT_OFFSET = 4;
constexpr std::uint32_t VALUE_OFFSET   = 12;

// Returns the address of the value of a console variable.
std::optional<std::uint32_t> find_variable(const Image32 &image, std::string_view name)
{
    for (auto &&text : image.find_strings(name))
    {
        for (auto &&variable : image.find_pointers(text))
        {
            if (image.to_address(image.at<std::uint32_t>(variable + DEFAULT_OFFSET)))
            {
                return variable + VALUE_OFFSET;
            }
        }
    }

    return {};
}

// Returns where the first call after pushing `number` goes.
auto find_call_after(const std::vector<Instruction32> &function, std::uint32_t number)
{
    auto push = std::ranges::find_if(function, [&](auto &&value) { return value.mnemonic == ZYDIS_MNEMONIC_PUSH && value.number == number; });
    auto call = std::ranges::find_if(push, function.end(), [](auto &&value) { return value.mnemonic == ZYDIS_MNEMONIC_CALL && value.number; });

    return call == function.end() ? 0 : call->number.value();
}

// Returns the global that points to the sound card struct. The setup reads the rate from it, which is 32 bytes in.
std::uint32_t find_output(const Image32 &image, const std::vector<Instruction32> &setup)
{
    constexpr std::uint32_t RATE_OFFSET = 32;
    for (std::size_t i = 1; i < setup.size(); ++i)
    {
        if (setup[i].memory != RATE_OFFSET || setup[i].base == ZYDIS_REGISTER_NONE)
        {
            continue;
        }

        for (auto j = i; j-- > 0;)
        {
            if (setup[j].target == setup[i].base && setup[j].memory && setup[j].base == ZYDIS_REGISTER_NONE)
            {
                return image.to_address(setup[j].memory.value()).value_or(0);
            }
        }
    }

    return 0;
}

} // namespace

std::expected<RoomCode, std::string> find_room_code(std::string_view file)
{
    auto image = Image32::load(file);
    if (!image)
    {
        return std::unexpected{"`hw.dll` is damaged."};
    }

    RoomCode code{};
    auto    &addresses = code.addresses;
    for (std::size_t i{}; i < ROOM_VALUE_COUNT; ++i)
    {
        addresses.room_values[i] = find_variable(image.value(), ROOM_VALUE_NAMES[i]).value_or(0);
    }

    addresses.room_type = find_variable(image.value(), "room_type").value_or(0);
    addresses.hisound   = find_variable(image.value(), "hisound").value_or(0);

    // The game's function for the effects also changes the variables when the player walks into another room, so it has their names.
    std::uint32_t              name{};
    std::vector<Instruction32> process{};
    for (auto &&text : image->find_strings(ROOM_VALUE_NAMES[0]))
    {
        name    = text;
        process = image->find_function(name, addresses.process_room);
        if (!process.empty())
        {
            break;
        }
    }

    constexpr auto ERROR_TEXT = "Couldn't find the room effects in `hw.dll`.";
    if (process.empty() || addresses.room_type == 0)
    {
        return std::unexpected{ERROR_TEXT};
    }

    constexpr std::uint32_t HIGHEST_RANDOM = 255;
    auto                    variable       = addresses.room_type - VALUE_OFFSET;
    auto                    setup          = image->find_function(variable, addresses.initialize_rooms);
    addresses.Cvar_SetValue                = find_call_after(process, image->to_pointer(name));
    addresses.Cvar_RegisterVariable        = find_call_after(setup, image->to_pointer(variable));
    addresses.RandomLong                   = find_call_after(process, HIGHEST_RANDOM);
    addresses.shm                          = find_output(image.value(), setup);

    // It reads the rooms from a table of 4-byte values, and the first address it moves into a register is the buffer it works on.
    auto table   = std::ranges::find_if(process, [&](auto &&value) { return value.is_indexed && image->to_address(value.memory.value_or(0)); });
    auto samples = std::ranges::find_if(
        process, [&](auto &&value) { return value.mnemonic == ZYDIS_MNEMONIC_MOV && image->to_address(value.number.value_or(0)); }
    );
    if (table == process.end() || samples == process.end())
    {
        return std::unexpected{ERROR_TEXT};
    }

    addresses.paintbuffer = image->to_address(samples->number.value()).value();
    code.rooms            = image->at<std::array<RoomValues, ROOM_COUNT>>(image->to_address(table->memory.value()).value());

    // Everything has to be there and make sense, because the helper calls and changes these without checking.
    bool is_complete = std::ranges::none_of(addresses.room_values, [](auto &&address) { return address == 0; })
                    && addresses.process_room != 0
                    && addresses.initialize_rooms != 0
                    && addresses.Cvar_SetValue != 0
                    && addresses.Cvar_RegisterVariable != 0
                    && addresses.RandomLong != 0
                    && addresses.shm != 0
                    && addresses.hisound != 0;
    for (auto &&room : code.rooms)
    {
        constexpr auto HIGHEST_VALUE = 10.0f;
        is_complete                  = is_complete && std::ranges::all_of(room, [](auto &&value) { return value >= 0.0f && value <= HIGHEST_VALUE; });
    }

    if (!is_complete)
    {
        return std::unexpected{ERROR_TEXT};
    }

    return code;
}

} // namespace source_dsp
