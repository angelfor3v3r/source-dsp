#pragma once

#include "goldsrc_types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

// What the plugin and its 32-bit helper program share. Both have to see the same layout, so there are no pointers or sizes in here.
namespace source_dsp
{

using RoomValues = std::array<float, ROOM_VALUE_COUNT>;

enum class RoomRequest : std::uint32_t
{
    Load = 0,
    Reset,
    RestartRandom,
    Process,
};

// The memory that both programs see. The plugin fills it in and sets an event, and the helper sets another one when it's done.
struct RoomExchange
{
    static constexpr std::size_t FRAME_COUNT = 256;
    static constexpr std::size_t PATH_SIZE   = 1024;

    RoomRequest request{};

    // Why loading failed, or 0.
    std::uint32_t windows_error{};

    // For `RoomRequest::Load`.
    GoldSrcAddresses                     addresses{};
    std::array<std::uint16_t, PATH_SIZE> library_path{};

    // For the DLLs that `hw.dll` needs.
    std::array<std::uint16_t, PATH_SIZE> game_directory{};

    // For `RoomRequest::Reset`. `RoomRequest::RestartRandom` only uses the seed.
    std::uint32_t seed{};
    RoomValues    values{};

    // For `RoomRequest::Process`, left and right.
    std::array<std::int32_t, 2 * FRAME_COUNT> samples{};
};

} // namespace source_dsp
