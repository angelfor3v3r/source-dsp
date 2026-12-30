#pragma once

#include "engine/engine.hpp"
#include "parameters.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace source_dsp
{

class Catalog;

// A preset that the user saved.
struct UserPreset
{
    // From the presets folder. A preset in another folder in there, like one from a pack, shows up in a submenu.
    std::filesystem::path path{};

    // The file's name without the extension, so renaming the file renames the preset.
    std::string name{};

    // Where the game's preset it's based on is in the catalog.
    std::size_t  slot{};
    PresetValues values{};
};

// Returns `Documents\Source DSP`, where everything that belongs to the user goes. It's empty if Windows doesn't have a Documents folder. This asks
// every time, since people can move their Documents.
std::filesystem::path user_directory();
std::filesystem::path user_presets_directory();

// Reads every preset file in there, and in its folders. Leaves out damaged ones, and those of games that aren't installed.
std::vector<UserPreset> read_user_presets(const std::filesystem::path &directory, const Catalog &catalog);

std::expected<void, std::string> save_user_preset(const std::filesystem::path &path, const SavedPreset &preset);

// Asks where to save a preset, starting in `directory`, and whether it may replace one with the same name. `window` is an `HWND`. Returns an empty
// path if the user cancels.
std::filesystem::path ask_for_preset_path(void *window, const std::filesystem::path &directory, const std::string &name);

} // namespace source_dsp
