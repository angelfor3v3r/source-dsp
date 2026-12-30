#include "effect_unit.hpp"

#include "block.hpp"
#include "engine/engine.hpp"
#include "fading_slot.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace source_dsp
{

void EffectUnit::process(Block &block, const Values &values, float mix, std::optional<SlotLevels> levels)
{
    bool is_at_start = std::exchange(m_is_at_start, false);
    if (is_at_start)
    {
        m_mix = mix;
    }

    if (mix == 0.0f && m_mix == 0.0f)
    {
        // Otherwise, the old sound is heard when the effect is turned back on.
        forget();

        return;
    }

    if ((m_values != values || m_levels != levels || !m_has_run) && !m_slot.is_fading())
    {
        auto preset = m_slot.preset();
        for (auto &&[parameter, value] : values)
        {
            if (parameter != UNUSED)
            {
                m_engine.set_parameter(preset, 0, parameter, value);
            }
        }

        if (m_has_run)
        {
            m_slot.start(preset, levels, DEFAULT_PROCESSOR_ORDER);
        }
        else
        {
            m_slot.reset(preset, levels, !is_at_start);
        }

        m_values = values;
        m_levels = levels;
    }

    auto wet = block;
    m_slot.process(wet);

    for (std::size_t i{}; i < BLOCK_FRAMES; ++i)
    {
        auto amount    = std::lerp(m_mix, mix, block_progress(i));
        auto gain      = mix_gain(m_mix_mode, amount);
        block[i].left  = (std::int32_t)(std::lerp((float)block[i].left, (float)wet[i].left, amount) * gain);
        block[i].right = (std::int32_t)(std::lerp((float)block[i].right, (float)wet[i].right, amount) * gain);
    }

    m_mix     = mix;
    m_has_run = true;
}

void EffectUnit::clear()
{
    forget();
    m_is_at_start = true;
}

void EffectUnit::forget()
{
    if (m_has_run)
    {
        m_slot.clear();
        m_has_run = false;
    }
}

} // namespace source_dsp
