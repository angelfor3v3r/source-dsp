#pragma once

#include "engine/engine.hpp"

#include <pluginterfaces/vst/vsttypes.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace source_dsp
{

constexpr std::size_t MAX_HISTORY_STEPS = 100;

// Everything that one edit changed, such as dragging a slider or an effect.
struct HistoryStep
{
    struct Parameter
    {
        Steinberg::Vst::ParamID id{};
        double                  before{};
        double                  after{};
    };

    struct Preset
    {
        std::size_t  slot{};
        PresetValues before{};
        PresetValues after{};
    };

    std::vector<Parameter> parameters{};
    std::vector<Preset>    presets{};
};

// The edits that can be undone. Only the ones from the editor are here, so automation and the host's own undo don't add any.
class History
{
public:
    // Everything noted between these two is one step, and they can be nested. `end` returns true if there's a new step.
    void begin() noexcept { ++m_depth; }
    bool end();

    // Ends the step no matter how many `end` calls are missing, like when the editor closes during a drag.
    bool finish();

    // The first note of a step is what undo goes back to, and the last one is what redo goes to. Does nothing outside of a step.
    void note(Steinberg::Vst::ParamID id, double value);
    void note(std::size_t slot, const PresetValues &values);

    // Returns the step to apply, or `nullptr` when there isn't one. It's only valid until the next edit.
    const HistoryStep *undo();
    const HistoryStep *redo();

    bool can_undo() const noexcept { return m_position > 0; }
    bool can_redo() const noexcept { return m_position < m_steps.size(); }

    void clear() noexcept;

private:
    std::vector<HistoryStep> m_steps{};

    // How many of the steps are done and not undone.
    std::size_t m_position{};

    HistoryStep  m_open_step{};
    std::int32_t m_depth{};
};

} // namespace source_dsp
