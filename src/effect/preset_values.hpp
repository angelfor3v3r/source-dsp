#pragma once

#include "catalog.hpp"
#include "engine/engine.hpp"
#include "engine/room_process.hpp"
#include "presets.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace source_dsp
{

// A value of an engine effect that can be changed in the editor.
struct PresetKnob
{
    std::string_view name{};
    std::string_view unit{};

    // Its place in the effect's values.
    std::size_t value{};

    float        minimum{};
    float        maximum{};
    std::int32_t decimals{};

    // Moves by ratios, so the low end of a frequency gets as much room as the high end.
    bool is_logarithmic{};

    // The engine plays 0 as 1, and many presets have 0 there.
    bool is_zero_one{};

    // The names of its values, for a knob that's really a list.
    std::span<const std::string_view> choices{};
};

std::string_view effect_name(ProcessorType type) noexcept;

// Returns the knobs that change how this effect sounds in its preset. Some values are ignored, depending on the others.
std::vector<PresetKnob> find_knobs(ProcessorType type, const ProcessorValues &values);

// Puts every value that has a knob in its range, and the others back to the preset's own. Added effects that don't fit are removed. The others keep
// their places if the preset's order can change, and move up otherwise.
PresetValues clean_values(const EnginePreset &preset, const PresetValues &values);

// A preset's changed values. Projects save these, even while the preset's game is missing.
struct PresetEdit
{
    PresetGame    game{};
    std::uint64_t fingerprint{};
    PresetValues  values{};

    bool operator== (const PresetEdit &) const = default;
};

// Returns the preset's changed values, or `nullptr` if it only has its own.
const PresetValues *find_edit(std::span<const PresetEdit> edits, const CatalogPreset &preset) noexcept;

// Adds, replaces or removes the preset's changed values. Its own values don't need an entry.
void store_edit(std::vector<PresetEdit> &edits, const CatalogPreset &preset, const PresetValues &values);

// Cleans the changed values from a saved project. Those of missing games stay as they are, unless another game has the same preset.
std::vector<PresetEdit> clean_edits(const Catalog &catalog, std::vector<PresetEdit> edits);

enum class PresetCheck : std::uint8_t
{
    Works = 0,
    Refused,

    // The engine to try it in didn't start, so nobody knows.
    Unavailable,
};

// Tries changed presets in its own copy of their engine, so values that crash it never get to play.
class PresetChecker
{
public:
    // This is slow the first time and after a crash, so never call it on an audio thread.
    PresetCheck check(const Catalog &catalog, std::size_t slot, const PresetValues &values);

private:
    std::unique_ptr<Engine>      m_engine{};
    std::unique_ptr<RoomProcess> m_room_process{};
};

} // namespace source_dsp
