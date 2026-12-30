#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace source_dsp
{

// A private copy of a game's DLL, since every copy has its own globals. The DLLs it needs still load from the game's folder, so Steam can't update
// those while it's loaded.
class Library
{
public:
    Library() = default;

    // Other DLLs that it needs can come from the original's folder. Windows uses one that's already loaded if it has the same name, even from another
    // game. `own_dependency` names one that has to come from the folder anyway. This is slow and allocates, so never call it on an audio thread.
    [[nodiscard]] static std::expected<Library, std::string> load(const std::filesystem::path &original_path, std::string_view own_dependency = {});

    // Loads the file itself instead of a copy, only to keep it loaded. If this fails, the DLLs that need it still load it themselves.
    static Library hold(const std::filesystem::path &path) noexcept;

    ~Library();

    Library(Library &&other) noexcept;
    Library &operator= (Library &&other) noexcept;

    auto *module() const noexcept { return m_module; }

    // Returns an exported function, or null.
    void *find(const char *name) const noexcept;

private:
    std::filesystem::path m_copy_path{};
    void                 *m_module{};
};

// Returns a new path for a temporary file, or an empty one if Windows' temporary folder is missing. It also deletes the files of hosts that crashed.
std::filesystem::path temporary_path(std::string_view extension);

// Why a Windows function failed, from its `GetLastError`. It's in English if Windows has that.
std::string windows_error_message(std::uint32_t error) noexcept;

// Keeps a crash inside a game's DLL from closing the host. A crash skips the destructors of everything that `function` called.
bool run_guarded(bool (*function)(void *), void *argument);

template <class Function>
bool run_guarded(Function &function)
{
    return run_guarded([](void *argument) -> bool { return (*(Function *)argument)(); }, &function);
}

} // namespace source_dsp
