#include "library.hpp"

#include "utility.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <Windows.h>

namespace source_dsp
{

namespace
{

// Deletes copies left behind by hosts that crashed. File names start with the ID of the process that made them.
void remove_stale_copies(const std::filesystem::path &directory)
{
    // A range `for` can throw when it moves to the next file.
    std::error_code error{};
    for (std::filesystem::directory_iterator file{directory, error}; !error && file != std::filesystem::directory_iterator{}; file.increment(error))
    {
        auto  process_id = std::strtoul(file_name(file->path()).c_str(), nullptr, 10);
        auto *process    = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
        if (process != nullptr)
        {
            CloseHandle(process);

            continue;
        }

        // This is what Windows says for an ID that nothing has. Anything else can be a host that this one isn't allowed to open.
        if (GetLastError() != ERROR_INVALID_PARAMETER)
        {
            continue;
        }

        // Another host can be deleting the same copy, so it's fine if this fails.
        std::error_code remove_error{};
        std::filesystem::remove(file->path(), remove_error);
    }
}

// While this exists, DLLs that need the one at `dependency` get exactly that one. Windows only takes this from a manifest file.
class DependencyScope
{
public:
    DependencyScope(const std::filesystem::path &dependency, const std::filesystem::path &manifest_path)
    {
        std::string escaped_path{};
        for (auto &&character : convert_text<std::string>(dependency.native()))
        {
            // `&` is the only character that a Windows path can have and XML has to escape.
            escaped_path += character == '&' ? std::string{"&amp;"} : std::string{character};
        }

        std::ofstream{manifest_path, std::ios::binary} << std::format(
            R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)"
            R"(<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0"><file name="{}" loadFrom="{}"/></assembly>)",
            file_name(dependency),
            escaped_path
        );

        ACTCTX settings{};
        settings.cbSize   = sizeof(settings);
        settings.lpSource = manifest_path.c_str();
        m_context         = CreateActCtx(&settings);
        if (m_context != INVALID_HANDLE_VALUE)
        {
            m_is_active = ActivateActCtx(m_context, &m_cookie) != FALSE;
        }

        std::error_code error{};
        std::filesystem::remove(manifest_path, error);
    }

    ~DependencyScope()
    {
        if (m_is_active)
        {
            DeactivateActCtx(0, m_cookie);
        }

        if (m_context != INVALID_HANDLE_VALUE)
        {
            ReleaseActCtx(m_context);
        }
    }

    DependencyScope(const DependencyScope &)             = delete;
    DependencyScope &operator= (const DependencyScope &) = delete;

private:
    HANDLE    m_context{};
    ULONG_PTR m_cookie{};
    bool      m_is_active{};
};

} // namespace

std::filesystem::path temporary_path(std::string_view extension)
{
    static std::atomic<std::uint32_t> g_file_count{};

    std::error_code error{};
    auto            directory = std::filesystem::temp_directory_path(error);

    // The path would start in the host's current folder otherwise.
    if (error)
    {
        return {};
    }

    directory /= "source-dsp";
    std::filesystem::create_directories(directory, error);
    remove_stale_copies(directory);

    // The VST3 and the CLAP each count on their own, so a host that loads both needs something else to tell them apart.
    auto plugin = (std::uintptr_t)&g_file_count;

    return directory / std::format("{}-{:x}-{}{}", GetCurrentProcessId(), plugin, g_file_count.fetch_add(1), extension);
}

std::string windows_error_message(std::uint32_t error) noexcept
{
    // With these, Windows makes a buffer that's big enough and stores its address in `text`.
    constexpr DWORD FLAGS = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;

    wchar_t *text{};
    auto     size = FormatMessage(FLAGS, nullptr, error, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), (wchar_t *)&text, 0, nullptr);
    if (size == 0)
    {
        size = FormatMessage(FLAGS, nullptr, error, 0, (wchar_t *)&text, 0, nullptr);
    }

    if (size == 0)
    {
        return std::format("Windows error {}.", error);
    }

    // They end with a new line.
    std::wstring_view line{text, size};
    auto              message = convert_text<std::string>(line.substr(0, line.find_last_not_of(L"\r\n ") + 1));
    LocalFree(text);

    return message;
}

std::expected<Library, std::string> Library::load(const std::filesystem::path &original_path, std::string_view own_dependency)
{
    std::error_code error{};
    auto            name = file_name(original_path);
    Library         library{};
    library.m_copy_path = temporary_path(".dll");
    std::filesystem::copy_file(original_path, library.m_copy_path, std::filesystem::copy_options::overwrite_existing, error);
    if (error)
    {
        return std::unexpected{std::format("Couldn't copy `{}`. {}", name, windows_error_message((std::uint32_t)error.value()))};
    }

    std::optional<DependencyScope> scope{};
    if (!own_dependency.empty())
    {
        scope.emplace(original_path.parent_path() / own_dependency, std::filesystem::path{library.m_copy_path}.replace_extension(".manifest"));
    }

    auto cookie        = AddDllDirectory(original_path.parent_path().c_str());
    library.m_module   = LoadLibraryEx(library.m_copy_path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto windows_error = GetLastError();
    if (cookie != nullptr)
    {
        RemoveDllDirectory(cookie);
    }

    if (library.m_module == nullptr)
    {
        return std::unexpected{std::format("Couldn't load `{}`. {}", name, windows_error_message(windows_error))};
    }

    return library;
}

Library Library::hold(const std::filesystem::path &path) noexcept
{
    Library library{};
    library.m_module = LoadLibraryEx(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);

    return library;
}

Library::~Library()
{
    if (m_module != nullptr)
    {
        FreeLibrary((HMODULE)m_module);
    }

    if (!m_copy_path.empty())
    {
        std::error_code error{};
        std::filesystem::remove(m_copy_path, error);
    }
}

Library::Library(Library &&other) noexcept : m_copy_path{std::exchange(other.m_copy_path, {})}, m_module{std::exchange(other.m_module, nullptr)} {}

Library &Library::operator= (Library &&other) noexcept
{
    // The old copy goes away with `other`.
    std::swap(m_copy_path, other.m_copy_path);
    std::swap(m_module, other.m_module);

    return *this;
}

void *Library::find(const char *name) const noexcept
{
    return (void *)GetProcAddress((HMODULE)m_module, name);
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wlanguage-extension-token"

bool run_guarded(bool (*function)(void *), void *argument)
{
    __try
    {
        return function(argument);
    }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_INT_DIVIDE_BY_ZERO)
    {
        return false;
    }
}

#pragma clang diagnostic pop

} // namespace source_dsp
