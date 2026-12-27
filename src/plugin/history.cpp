#include "history.hpp"

#include "engine/engine.hpp"

#include <pluginterfaces/vst/vsttypes.h>

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace source_dsp
{

namespace
{

// The first value of something in a step is what it was before, and the last one is what it is after.
template <class Change, class Key, class Value>
void note_change(std::vector<Change> &changes, Key Change::*key_member, Key key, const Value &value)
{
    auto found = std::ranges::find(changes, key, key_member);
    if (found == changes.end())
    {
        changes.emplace_back(key, value, value);

        return;
    }

    found->after = value;
}

} // namespace

bool History::end()
{
    if (m_depth == 0 || --m_depth > 0)
    {
        return false;
    }

    auto step       = std::exchange(m_open_step, {});
    auto is_useless = [](auto &&change) { return change.before == change.after; };
    std::erase_if(step.parameters, is_useless);
    std::erase_if(step.presets, is_useless);
    if (step.parameters.empty() && step.presets.empty())
    {
        return false;
    }

    // A new edit replaces the ones that were undone.
    m_steps.resize(m_position);
    if (m_steps.size() == MAX_HISTORY_STEPS)
    {
        m_steps.erase(m_steps.begin());
    }

    m_steps.emplace_back(std::move(step));
    m_position = m_steps.size();

    return true;
}

bool History::finish()
{
    m_depth = std::min(m_depth, 1);

    return end();
}

void History::note(Steinberg::Vst::ParamID id, double value)
{
    if (m_depth > 0)
    {
        note_change(m_open_step.parameters, &HistoryStep::Parameter::id, id, value);
    }
}

void History::note(std::size_t slot, const PresetValues &values)
{
    if (m_depth > 0)
    {
        note_change(m_open_step.presets, &HistoryStep::Preset::slot, slot, values);
    }
}

const HistoryStep *History::undo()
{
    finish();

    return can_undo() ? &m_steps[--m_position] : nullptr;
}

const HistoryStep *History::redo()
{
    finish();

    return can_redo() ? &m_steps[m_position++] : nullptr;
}

void History::clear() noexcept
{
    *this = {};
}

} // namespace source_dsp
