// Half-Life only has a 32-bit engine, which a 64-bit DAW can't load. This small 32-bit program loads it and runs its room effects for the plugin. The
// plugin starts it, and Windows closes it together with the DAW.

#include "goldsrc_types.hpp"
#include "protocol.hpp"
#include "utility.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>

// clang-format off
#include <Windows.h>
#include <avrt.h>
// clang-format on

using namespace source_dsp;

namespace
{

// The game mixes at 11025 Hz and doubles that for its room effects.
constexpr std::int32_t LOW_RATE  = 11025;
constexpr std::int32_t HIGH_RATE = 22050;

Random g_random{};
dma_t  g_shm{.speed = LOW_RATE, .mix_speed = HIGH_RATE};

std::int32_t __cdecl next_random(std::int32_t minimum, std::int32_t maximum)
{
    return g_random.next(minimum, maximum);
}

class GoldSrcEngine
{
public:
    // Returns a Windows error, or 0.
    DWORD load(const RoomExchange &exchange)
    {
        AddDllDirectory((const wchar_t *)exchange.game_directory.data());
        m_base = (std::byte *)LoadLibraryEx(
            (const wchar_t *)exchange.library_path.data(), nullptr, LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32
        );
        if (m_base == nullptr)
        {
            return GetLastError();
        }

        m_addresses = exchange.addresses;

        // These need the rest of the game. We write to the variables ourselves, so nothing has to happen here.
        constexpr std::array RETURN{std::byte{0xC3}};
        write_code(m_addresses.Cvar_RegisterVariable, RETURN);
        write_code(m_addresses.Cvar_SetValue, RETURN);

        // Jumps to our own random numbers, so the same seed always sounds the same.
        std::array<std::byte, 5> jump{std::byte{0xE9}};
        auto                     distance = (std::int32_t)((std::byte *)(RandomLongFn)next_random - (m_base + m_addresses.RandomLong + jump.size()));
        std::memcpy(jump.data() + 1, &distance, sizeof(distance));
        write_code(m_addresses.RandomLong, jump);

        at<dma_t *>(m_addresses.shm) = &g_shm;

        // The game's high quality sound setting, which mixes at `HIGH_RATE`.
        at<float>(m_addresses.hisound) = 1.0f;

        return 0;
    }

    // Starts over from silence.
    void reset(const RoomValues &values, std::uint32_t seed) noexcept
    {
        g_random.restart(seed);

        // The setup forgets the old delays without freeing them. The game only frees one when its value goes to 0.
        if (m_is_set_up)
        {
            set({});
            std::memset(&at<std::int32_t>(m_addresses.paintbuffer), 0, 2 * sizeof(std::int32_t));
            run(1);
        }

        ((InitializeRoomsFn)(m_base + m_addresses.initialize_rooms))();
        m_is_set_up = true;
        set(values);
    }

    void process(std::array<std::int32_t, 2 * RoomExchange::FRAME_COUNT> &samples) noexcept
    {
        auto *buffer = &at<std::int32_t>(m_addresses.paintbuffer);
        std::ranges::copy(samples, buffer);
        run(RoomExchange::FRAME_COUNT);
        std::copy_n(buffer, samples.size(), samples.begin());
    }

private:
    template <class T>
    T &at(std::uint32_t address) const noexcept
    {
        return *(T *)(m_base + address);
    }

    template <std::size_t SIZE>
    void write_code(std::uint32_t address, const std::array<std::byte, SIZE> &code) const noexcept
    {
        DWORD protection{};
        VirtualProtect(m_base + address, SIZE, PAGE_EXECUTE_READWRITE, &protection);
        std::memcpy(m_base + address, code.data(), SIZE);
        VirtualProtect(m_base + address, SIZE, protection, &protection);
        FlushInstructionCache(GetCurrentProcess(), m_base + address, SIZE);
    }

    void set(const RoomValues &values) const noexcept
    {
        // Any room but 0, which turns the effects off. What it sounds like comes from the values.
        at<float>(m_addresses.room_type) = 1.0f;
        for (std::size_t i{}; i < values.size(); ++i)
        {
            at<float>(m_addresses.room_values[i]) = values[i];
        }
    }

    void run(std::int32_t frame_count) const noexcept { ((ProcessRoomFn)(m_base + m_addresses.process_room))(frame_count, 1, 1); }

    std::byte       *m_base{};
    GoldSrcAddresses m_addresses{};
    bool             m_is_set_up{};
};

} // namespace

// The command line has the handles of the shared memory and the two events.
int WINAPI wWinMain(HINSTANCE, HINSTANCE, wchar_t *, int)
{
    if (__argc != 4)
    {
        return 1;
    }

    // A crash should end this quietly. The plugin notices and passes the sound through.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);

    auto  handle   = [](std::size_t index) noexcept { return (HANDLE)(std::uintptr_t)std::wcstoul(__wargv[index], nullptr, 10); };
    auto *exchange = (RoomExchange *)MapViewOfFile(handle(1), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RoomExchange));
    if (exchange == nullptr)
    {
        return 1;
    }

    GoldSrcEngine engine{};
    while (WaitForSingleObject(handle(2), INFINITE) == WAIT_OBJECT_0)
    {
        switch (exchange->request)
        {
        case RoomRequest::Load:
        {
            exchange->windows_error = engine.load(*exchange);

            // An audio thread waits for this one, so it has to go before the DAW's other audio threads. Loading is too slow to do like that.
            DWORD index{};
            auto *task = AvSetMmThreadCharacteristics(L"Pro Audio", &index);
            if (task == nullptr || AvSetMmThreadPriority(task, AVRT_PRIORITY_CRITICAL) == FALSE)
            {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
            }

            break;
        }

        case RoomRequest::Reset:
        {
            engine.reset(exchange->values, exchange->seed);

            break;
        }

        case RoomRequest::RestartRandom:
        {
            g_random.restart(exchange->seed);

            break;
        }

        case RoomRequest::Process:
        {
            engine.process(exchange->samples);

            break;
        }
        }

        SetEvent(handle(3));
    }

    return 0;
}
