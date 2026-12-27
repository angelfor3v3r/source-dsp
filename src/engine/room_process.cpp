#include "room_process.hpp"

#include "engine.hpp"
#include "goldsrc_helper/protocol.hpp"
#include "library.hpp"
#include "room_code.hpp"
#include "utility.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#include <Windows.h>

namespace source_dsp
{

namespace
{

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"

// The build puts the 32-bit program in here, so it doesn't have to be installed next to the plugin.
constexpr std::uint8_t HELPER_PROGRAM[]{
#embed "generated/goldsrc_helper.exe"
};

#pragma clang diagnostic pop

// Far longer than it ever takes. After this, the helper counts as gone.
constexpr DWORD REPLY_MILLISECONDS = 250;

// Most replies are here long before this.
constexpr std::chrono::microseconds SPIN_TIME{200};

} // namespace

void HandleCloser::operator() (void *handle) const noexcept
{
    CloseHandle(handle);
}

void ViewCloser::operator() (RoomExchange *view) const noexcept
{
    UnmapViewOfFile(view);
}

TemporaryFile::~TemporaryFile()
{
    if (!m_path.empty())
    {
        std::error_code error{};
        std::filesystem::remove(m_path, error);
    }
}

TemporaryFile &TemporaryFile::operator= (TemporaryFile &&other) noexcept
{
    // The old file goes away with `other`.
    std::swap(m_path, other.m_path);

    return *this;
}

RoomProcess::~RoomProcess()
{
    if (m_process != nullptr)
    {
        // It only has a private copy of the game's code in memory, so there's nothing to save. Wait, since its files can't be deleted before it's
        // gone.
        constexpr DWORD TIMEOUT_MILLISECONDS = 1000;
        TerminateProcess(m_process.get(), 0);
        WaitForSingleObject(m_process.get(), TIMEOUT_MILLISECONDS);
    }
}

bool RoomProcess::reset(const RoomValues &values, std::uint32_t seed) noexcept
{
    m_exchange->values = values;
    m_exchange->seed   = seed;

    return send(RoomRequest::Reset, REPLY_MILLISECONDS);
}

bool RoomProcess::restart_random(std::uint32_t seed) noexcept
{
    m_exchange->seed = seed;

    return send(RoomRequest::RestartRandom, REPLY_MILLISECONDS);
}

bool RoomProcess::process(std::span<StereoSample, FRAME_COUNT> frames) noexcept
{
    static_assert(sizeof(m_exchange->samples) == FRAME_COUNT * sizeof(StereoSample));

    std::memcpy(m_exchange->samples.data(), frames.data(), frames.size_bytes());
    if (!send(RoomRequest::Process, REPLY_MILLISECONDS))
    {
        return false;
    }

    std::memcpy(frames.data(), m_exchange->samples.data(), frames.size_bytes());

    return true;
}

bool RoomProcess::send(RoomRequest request, std::uint32_t timeout_milliseconds) noexcept
{
    if (m_is_broken)
    {
        return false;
    }

    m_exchange->request = request;
    SetEvent(m_request_event.get());

    // Waiting for the process too notices a crash right away.
    std::array handles{m_done_event.get(), m_process.get()};
    auto       wait = [&](DWORD milliseconds) noexcept { return WaitForMultipleObjects(handles.size(), handles.data(), FALSE, milliseconds); };

    // Sleeping right away would give this core to another busy thread, which can keep it for milliseconds.
    auto  end    = std::chrono::steady_clock::now() + SPIN_TIME;
    DWORD result = WAIT_TIMEOUT;
    while (result == WAIT_TIMEOUT && std::chrono::steady_clock::now() < end)
    {
        result = wait(0);
    }

    if (result == WAIT_TIMEOUT)
    {
        result = wait(timeout_milliseconds);
    }

    m_is_broken = result != WAIT_OBJECT_0;

    return !m_is_broken;
}

std::expected<std::shared_ptr<RoomLibrary>, std::string> RoomLibrary::load(const std::filesystem::path &game_directory)
{
    auto path = game_directory / "hw.dll";
    auto file = read_file(path);
    if (!file)
    {
        return std::unexpected{std::move(file.error())};
    }

    auto code = find_room_code(file.value());
    if (!code)
    {
        return std::unexpected{std::move(code.error())};
    }

    auto library              = std::make_shared<RoomLibrary>(Key{});
    library->m_game_directory = game_directory;
    library->m_code           = code.value();

    // The helper loads a copy, so the game's own file stays free.
    auto write = [](const char *extension, std::span<const char> contents) -> std::expected<TemporaryFile, std::string>
    {
        TemporaryFile copy{temporary_path(extension)};
        std::ofstream stream{copy.path(), std::ios::binary};
        stream.write(contents.data(), (std::streamsize)contents.size());
        stream.close();
        if (!stream)
        {
            return std::unexpected{std::format("Couldn't write `{}`.", file_name(copy.path()))};
        }

        return copy;
    };

    auto copy = write(".dll", file.value());
    if (!copy)
    {
        return std::unexpected{std::move(copy.error())};
    }

    auto helper = write(".exe", {(const char *)HELPER_PROGRAM, sizeof(HELPER_PROGRAM)});
    if (!helper)
    {
        return std::unexpected{std::move(helper.error())};
    }

    library->m_library_copy = std::move(copy.value());
    library->m_helper       = std::move(helper.value());

    return library;
}

std::expected<std::unique_ptr<RoomProcess>, std::string> RoomLibrary::start() const
{
    auto fail = [](DWORD error) noexcept
    { return std::unexpected{std::format("Couldn't start the helper for Half-Life. {}", windows_error_message(error))}; };
    auto                room = std::make_unique<RoomProcess>(RoomProcess::Key{});
    SECURITY_ATTRIBUTES inherited{.nLength = sizeof(inherited), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE};
    room->m_memory.reset(CreateFileMapping(INVALID_HANDLE_VALUE, &inherited, PAGE_READWRITE, 0, sizeof(RoomExchange), nullptr));
    room->m_request_event.reset(CreateEvent(&inherited, FALSE, FALSE, nullptr));
    room->m_done_event.reset(CreateEvent(&inherited, FALSE, FALSE, nullptr));
    room->m_job.reset(CreateJobObject(nullptr, nullptr));
    if (room->m_memory == nullptr || room->m_request_event == nullptr || room->m_done_event == nullptr || room->m_job == nullptr)
    {
        return fail(GetLastError());
    }

    room->m_exchange.reset((RoomExchange *)MapViewOfFile(room->m_memory.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RoomExchange)));
    if (room->m_exchange == nullptr)
    {
        return fail(GetLastError());
    }

    // Windows closes the helper when this handle goes away, even if the host crashes.
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (SetInformationJobObject(room->m_job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)) == FALSE)
    {
        return fail(GetLastError());
    }

    // Only pass on these handles. The host can have others that a new process shouldn't keep open.
    std::array handles{room->m_memory.get(), room->m_request_event.get(), room->m_done_event.get()};
    SIZE_T     list_size{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &list_size);
    std::vector<std::byte> list_memory(list_size);

    STARTUPINFOEX startup{};
    startup.StartupInfo.cb  = sizeof(startup);
    startup.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)list_memory.data();
    if (InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &list_size) == FALSE
        || UpdateProcThreadAttribute(
               startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(), handles.size() * sizeof(HANDLE), nullptr, nullptr
           ) == FALSE)
    {
        return fail(GetLastError());
    }

    // Windows only uses the lower 32 bits of handles, so the 32-bit program can read them.
    auto command = std::format(
        L"\"{}\" {} {} {}",
        m_helper.path().wstring(),
        (std::uint32_t)(std::uintptr_t)handles[0],
        (std::uint32_t)(std::uintptr_t)handles[1],
        (std::uint32_t)(std::uintptr_t)handles[2]
    );

    PROCESS_INFORMATION process{};
    auto                is_started = CreateProcess(
        m_helper.path().c_str(),
        command.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
        nullptr,
        nullptr,
        &startup.StartupInfo,
        &process
    );
    auto error = GetLastError();
    DeleteProcThreadAttributeList(startup.lpAttributeList);

    if (is_started == FALSE)
    {
        return fail(error);
    }

    Handle thread{process.hThread};

    room->m_process.reset(process.hProcess);

    if (AssignProcessToJobObject(room->m_job.get(), process.hProcess) == FALSE)
    {
        return fail(GetLastError());
    }

    ResumeThread(thread.get());

    auto copy_path = [](const std::filesystem::path &path, std::span<std::uint16_t> output)
    {
        auto &text = path.native();
        if (text.size() >= output.size())
        {
            return false;
        }

        std::ranges::copy(text, output.begin());

        return true;
    };

    if (!copy_path(m_library_copy.path(), room->m_exchange->library_path) || !copy_path(m_game_directory, room->m_exchange->game_directory))
    {
        return fail(ERROR_FILENAME_EXCED_RANGE);
    }

    room->m_exchange->addresses = m_code.addresses;

    constexpr DWORD LOAD_MILLISECONDS = 10000;
    if (!room->send(RoomRequest::Load, LOAD_MILLISECONDS))
    {
        return std::unexpected{"The helper for Half-Life stopped working."};
    }

    if (room->m_exchange->windows_error != 0)
    {
        return std::unexpected{std::format("Couldn't load `hw.dll`. {}", windows_error_message(room->m_exchange->windows_error))};
    }

    return room;
}

} // namespace source_dsp
