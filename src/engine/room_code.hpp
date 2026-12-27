#pragma once

#include "goldsrc_helper/goldsrc_types.hpp"
#include "goldsrc_helper/protocol.hpp"

#include <array>
#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

namespace source_dsp
{

// Room 0 is off.
constexpr std::size_t ROOM_COUNT = 29;

// What Half-Life's 32-bit `hw.dll` has for its room effects.
struct RoomCode
{
    GoldSrcAddresses                   addresses{};
    std::array<RoomValues, ROOM_COUNT> rooms{};
};

// Finds the room effects by the names of their console variables, so this doesn't depend on one version of the game. `file` is all of `hw.dll`.
[[nodiscard]] std::expected<RoomCode, std::string> find_room_code(std::string_view file);

} // namespace source_dsp
