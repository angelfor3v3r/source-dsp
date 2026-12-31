#include "user_presets.hpp"

#include "effect/catalog.hpp"
#include "effect/preset_values.hpp"
#include "engine/engine.hpp"
#include "parameters.hpp"
#include "utility.hpp"

#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/base/smartpointer.h>
#include <public.sdk/source/common/memorystream.h>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <vector>

// The other Windows headers need this one first.
// clang-format off
#include <Windows.h>
#include <cderr.h>
#include <combaseapi.h>
#include <commdlg.h>
#include <KnownFolders.h>
#include <ShlObj.h>
// clang-format on

using namespace Steinberg;

namespace source_dsp
{

namespace
{

constexpr auto EXTENSION = L".sdpreset";

// Files come from other people too, and a real one has less than 1 KB.
constexpr std::size_t MAX_FILE_BYTES = 64 * 1024;

// Windows doesn't care about upper and lower case, and the files can come from anywhere.
bool is_preset_file(const std::filesystem::path &path) noexcept
{
    return CompareStringOrdinal(path.extension().c_str(), -1, EXTENSION, -1, TRUE) == CSTR_EQUAL;
}

} // namespace

std::filesystem::path user_directory()
{
    wchar_t *documents{};
    auto     result = SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &documents);
    auto     path   = result == S_OK ? std::filesystem::path{documents} / "Source DSP" : std::filesystem::path{};
    CoTaskMemFree(documents);

    return path;
}

std::filesystem::path user_presets_directory()
{
    auto directory = user_directory();

    return directory.empty() ? directory : directory / "Presets";
}

std::vector<UserPreset> read_user_presets(const std::filesystem::path &directory, const Catalog &catalog)
{
    std::vector<UserPreset>                       presets{};
    std::error_code                               error{};
    std::filesystem::recursive_directory_iterator end{};
    for (std::filesystem::recursive_directory_iterator file{directory, std::filesystem::directory_options::skip_permission_denied, error};
         !error && file != end;
         file.increment(error))
    {
        std::error_code size_error{};
        auto            size = file->file_size(size_error);
        if (!is_preset_file(file->path()) || size_error || size > MAX_FILE_BYTES)
        {
            continue;
        }

        auto contents = read_file(file->path());
        if (!contents)
        {
            continue;
        }

        auto stream = owned(new MemoryStream{contents->data(), (TSize)contents->size()});
        auto saved  = read_preset(stream);
        if (!saved)
        {
            continue;
        }

        for (std::size_t slot = 1; slot < PRESET_SLOT_COUNT; ++slot)
        {
            auto &preset = catalog[slot];

            // Several games can have the same preset, but only one of them is listed.
            if (!preset.is_listed || preset.identity.fingerprint != saved->identity.fingerprint)
            {
                continue;
            }

            // Without any changes, it's just the game's own preset.
            auto values = clean_values(preset.effects, saved->values);
            if (values != preset.effects.values)
            {
                presets.emplace_back(
                    file->path().lexically_relative(directory), convert_text<std::string>(file->path().stem().native()), slot, values
                );
            }

            break;
        }
    }

    return presets;
}

std::expected<void, std::string> save_user_preset(const std::filesystem::path &path, const SavedPreset &preset)
{
    auto stream = owned(new MemoryStream{});
    if (!write_preset(stream, preset))
    {
        return std::unexpected{"Couldn't save the preset."};
    }

    return write_file(path, {stream->getData(), (std::size_t)stream->getSize()});
}

std::filesystem::path ask_for_preset_path(void *window, const std::filesystem::path &directory, const std::string &name)
{
    // The longest path that Windows allows, with its null terminator.
    constexpr std::size_t MAX_PATH_SIZE = 32768;

    // Windows writes the chosen path in here. With only a name, it could open the last folder that was used instead.
    auto file = (directory / convert_text<std::wstring>(name)).native();
    file.resize(MAX_PATH_SIZE);

    OPENFILENAME dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner   = (HWND)window;
    dialog.lpstrFilter = L"Source DSP preset (*.sdpreset)\0*.sdpreset\0";
    dialog.lpstrFile   = file.data();
    dialog.nMaxFile    = (DWORD)file.size();
    dialog.lpstrTitle  = L"Save preset";
    dialog.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;

    // Without the dot.
    dialog.lpstrDefExt = EXTENSION + 1;

    auto is_saved = GetSaveFileName(&dialog);
    if (is_saved == FALSE && CommDlgExtendedError() == FNERR_INVALIDFILENAME)
    {
        // Windows doesn't open the dialog if it can't use the name, so this tries again without one.
        file.front()           = L'\0';
        dialog.lpstrInitialDir = directory.c_str();
        is_saved               = GetSaveFileName(&dialog);
    }

    if (is_saved == FALSE)
    {
        return {};
    }

    std::filesystem::path path{file.c_str()};
    if (is_preset_file(path))
    {
        return path;
    }

    // Windows doesn't add ours if the name already has another extension, and then the menu wouldn't find the file. It also only asked about
    // replacing the other name.
    path += EXTENSION;

    std::error_code error{};
    if (std::filesystem::exists(path, error))
    {
        auto question = convert_text<std::wstring>(std::format("{} already exists.\nDo you want to replace it?", file_name(path)));
        if (MessageBox(dialog.hwndOwner, question.c_str(), dialog.lpstrTitle, MB_YESNO | MB_ICONWARNING) != IDYES)
        {
            return {};
        }
    }

    return path;
}

} // namespace source_dsp
