#include "parameter_types.hpp"

#include "parameters.hpp"
#include "utility.hpp"

#include <pluginterfaces/base/fplatform.h>
#include <pluginterfaces/vst/vsttypes.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>

using namespace Steinberg;

namespace source_dsp
{

namespace
{

// Hosts can ask for the text of anything. The SDK throws if a list has no entry for it, and its text only has room for normal numbers.
auto clean_normalized(double normalized)
{
    return std::isnan(normalized) ? 0.0 : std::clamp(normalized, 0.0, 1.0);
}

} // namespace

Vst::ParamValue PLUGIN_API EffectParameter::toPlain(Vst::ParamValue normalized) const
{
    auto plain = to_plain(info.id, clean_normalized(normalized));

    return info.stepCount != 0 ? std::round(plain) : plain;
}

Vst::ParamValue PLUGIN_API EffectParameter::toNormalized(Vst::ParamValue plain) const
{
    return std::clamp(to_normalized(info.id, plain), 0.0, 1.0);
}

bool PLUGIN_API EffectParameter::fromString(const Vst::TChar *string, Vst::ParamValue &normalized) const
{
    auto plain = read(convert_text<std::string>(string));
    if (!plain)
    {
        return false;
    }

    normalized = toNormalized(std::clamp(plain.value(), getMin(), getMax()));

    return true;
}

std::optional<double> EffectParameter::read(const std::string &text) const
{
    return parse_number(text);
}

void PLUGIN_API StepsParameter::toString(Vst::ParamValue normalized, Vst::String128 string) const
{
    auto ticks = std::lround(toPlain(normalized));
    copy_text(std::format("{}:{:02}", ticks / TICKS_PER_STEP, ticks % TICKS_PER_STEP), std::span{string, std::size(Vst::String128{})});
}

std::optional<double> StepsParameter::read(const std::string &text) const
{
    auto steps = parse_number(text);
    if (!steps)
    {
        return {};
    }

    auto   colon = text.find(':');
    double ticks{};
    if (colon != std::string::npos)
    {
        ticks = parse_number(text.substr(colon + 1)).value_or(0.0);
    }

    return steps.value() * TICKS_PER_STEP + ticks;
}

void PLUGIN_API PanParameter::toString(Vst::ParamValue normalized, Vst::String128 string) const
{
    auto percent = std::lround(toPlain(normalized));
    auto text    = percent == 0 ? std::string{"C"} : std::format("{}{}", std::abs(percent), percent < 0 ? 'L' : 'R');
    copy_text(text, std::span{string, std::size(Vst::String128{})});
}

std::optional<double> PanParameter::read(const std::string &text) const
{
    auto percent = parse_number(text);
    if (!percent && text.find_first_of("cC") != std::string::npos)
    {
        return 0.0;
    }

    if (!percent)
    {
        return {};
    }

    return text.find_first_of("lL") != std::string::npos ? -std::abs(percent.value()) : percent.value();
}

void PLUGIN_API SwitchParameter::toString(Vst::ParamValue normalized, Vst::String128 string) const
{
    copy_text(std::string_view{toPlain(normalized) != 0.0 ? "On" : "Off"}, std::span{string, std::size(Vst::String128{})});
}

std::optional<double> SwitchParameter::read(const std::string &text) const
{
    auto is_text = [&](std::string_view name)
    { return std::ranges::equal(text, name, [](std::uint8_t left, std::uint8_t right) { return std::tolower(left) == right; }); };
    if (is_text("on"))
    {
        return 1.0;
    }

    if (is_text("off"))
    {
        return 0.0;
    }

    return parse_number(text);
}

Vst::ParamValue PLUGIN_API ListParameter::toPlain(Vst::ParamValue normalized) const
{
    return std::round(to_plain(info.id, clean_normalized(normalized)));
}

} // namespace source_dsp
