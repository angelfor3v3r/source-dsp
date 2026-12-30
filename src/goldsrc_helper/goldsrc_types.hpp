#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// Everything that the helper uses from inside Half-Life's `hw.dll`, in one place for when an update changes something. Only use the game's own name
// if it's in the DLL, in Valve's Half-Life SDK or in the public source of Quake. Everything else gets our own name.
namespace source_dsp
{

using InitializeRoomsFn = void(__cdecl *)();
using ProcessRoomFn     = void(__cdecl *)(std::int32_t frame_count, std::int32_t is_filter_on, std::int32_t is_reverb_on);
using RandomLongFn      = std::int32_t(__cdecl *)(std::int32_t minimum, std::int32_t maximum);

// A console variable. The game is 32-bit, and the plugin reads this from its file, so these are addresses instead of pointers.
struct cvar_t
{
    std::uint32_t name{};
    std::uint32_t string{}; // The default.
    std::int32_t  flags{};
    float         value{};
    std::uint32_t next{};
};

static_assert(sizeof(cvar_t) == 20);

// What the game knows about the sound card. The room effects only read the two speeds.
struct dma_t
{
    std::uint8_t m_pad_00[32]{}; // 0
    std::int32_t speed{};
    std::int32_t mix_speed{};
    std::uint8_t m_pad_01[4]{}; // 40
};

static_assert(offsetof(dma_t, speed) == 32 && offsetof(dma_t, mix_speed) == 36);

constexpr std::size_t ROOM_VALUE_COUNT = 9;

// The game's variables for a room, in the order of its table.
inline constexpr std::array<const char *, ROOM_VALUE_COUNT> ROOM_VALUE_NAMES{
    "room_lp", "room_mod", "room_size", "room_refl", "room_rvblp", "room_delay", "room_feedback", "room_dlylp", "room_left"
};

// Where things are in the DLL, counted from its start. For a console variable, it's where its value is.
struct GoldSrcAddresses
{
    std::uint32_t initialize_rooms{};
    std::uint32_t process_room{};
    std::uint32_t Cvar_RegisterVariable{};
    std::uint32_t Cvar_SetValue{};
    std::uint32_t RandomLong{};

    // A pointer to a `dma_t`.
    std::uint32_t shm{};

    // Pairs of 32-bit integers.
    std::uint32_t paintbuffer{};

    std::uint32_t room_type{};
    std::uint32_t hisound{};

    std::array<std::uint32_t, ROOM_VALUE_COUNT> room_values{};
};

} // namespace source_dsp
