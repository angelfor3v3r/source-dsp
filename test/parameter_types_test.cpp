#include "plugin/parameter_types.hpp"
#include "plugin/parameters.hpp"
#include "utility.hpp"

#include <gtest/gtest.h>
#include <pluginterfaces/base/fstrdefs.h>
#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/vst/vsttypes.h>

#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

using namespace source_dsp;
using namespace Steinberg;

namespace
{

template <class T>
auto make_parameter(Parameter parameter, int32 step_count = 0)
{
    auto &range = PARAMETER_RANGES[parameter];

    return T{STR16("Test"), (Vst::ParamID)parameter, nullptr, range.minimum, range.maximum, range.initial, step_count};
}

auto to_text(const Vst::Parameter &parameter, double normalized)
{
    Vst::String128 string{};
    parameter.toString(normalized, string);

    return convert_text<std::string>(string);
}

// Returns the value that's meant by a typed text.
std::optional<double> read(const Vst::Parameter &parameter, std::string_view text)
{
    Vst::ParamValue normalized{};
    if (!parameter.fromString(convert_text<std::u16string>(text).c_str(), normalized))
    {
        return {};
    }

    return parameter.toPlain(normalized);
}

auto make_steps()
{
    auto &range = PARAMETER_RANGES[Parameter::DelaySteps];

    return make_parameter<StepsParameter>(Parameter::DelaySteps, (int32)(range.maximum - range.minimum));
}

// Automation can stop between two steps, and then the window has to show the one that plays.
TEST(ParameterTypesTest, ShowsTheStepThatPlays)
{
    ListParameter filter{STR16("Test"), Parameter::DelayFilterType};
    for (auto &&name : {STR16("Off"), STR16("Lowpass"), STR16("Highpass"), STR16("Bandpass")})
    {
        filter.appendString(name);
    }

    auto &range = PARAMETER_RANGES[Parameter::DelayFilterType];
    ASSERT_EQ((double)filter.getInfo().stepCount, range.maximum - range.minimum);
    EXPECT_EQ(to_text(filter, 0.2), "Lowpass");
    EXPECT_EQ(to_text(filter, 1.0), "Bandpass");

    // There's no entry for these, so they used to throw.
    EXPECT_EQ(to_text(filter, 1.5), "Bandpass");
    EXPECT_EQ(to_text(filter, -0.5), "Off");
    EXPECT_EQ(to_text(filter, std::numeric_limits<double>::quiet_NaN()), "Off");

    auto steps = make_steps();
    for (std::size_t i{}; i <= 1000; ++i)
    {
        auto normalized = (double)i / 1000.0;
        EXPECT_EQ(filter.toPlain(normalized), std::round(to_plain(Parameter::DelayFilterType, normalized))) << normalized;
        EXPECT_EQ(steps.toPlain(normalized), std::round(to_plain(Parameter::DelaySteps, normalized))) << normalized;
    }

    EXPECT_EQ(to_text(steps, to_normalized(Parameter::DelaySteps, 192.0)), "4:00");
    EXPECT_EQ(to_text(steps, to_normalized(Parameter::DelaySteps, 192.8)), "4:01");
}

// The SDK writes numbers without checking whether they fit, so these used to crash.
TEST(ParameterTypesTest, ShowsNumbersThatMakeNoSense)
{
    auto steps = make_steps();
    auto pan   = make_parameter<PanParameter>(Parameter::DelayPan);
    auto mix   = make_parameter<EffectParameter>(Parameter::Mix);
    for (auto &&parameter : std::initializer_list<const Vst::Parameter *>{&steps, &pan, &mix})
    {
        SCOPED_TRACE(parameter->getInfo().id);
        EXPECT_EQ(to_text(*parameter, std::numeric_limits<double>::quiet_NaN()), to_text(*parameter, 0.0));
        EXPECT_EQ(to_text(*parameter, -1e300), to_text(*parameter, 0.0));
        EXPECT_EQ(to_text(*parameter, 1e300), to_text(*parameter, 1.0));
        EXPECT_EQ(to_text(*parameter, std::numeric_limits<double>::infinity()), to_text(*parameter, 1.0));
    }
}

TEST(ParameterTypesTest, ReadsTypedText)
{
    auto steps = make_steps();
    EXPECT_EQ(read(steps, "4:24"), 216.0);
    EXPECT_EQ(read(steps, "4.5"), 216.0);
    EXPECT_EQ(read(steps, "100"), PARAMETER_RANGES[Parameter::DelaySteps].maximum);
    EXPECT_EQ(read(steps, "nothing"), std::nullopt);

    auto pan = make_parameter<PanParameter>(Parameter::DelayPan);
    EXPECT_NEAR(read(pan, "30L").value_or(0.0), -30.0, 1e-9);
    EXPECT_NEAR(read(pan, "-30").value_or(0.0), -30.0, 1e-9);
    EXPECT_NEAR(read(pan, "30R").value_or(0.0), 30.0, 1e-9);
    EXPECT_EQ(read(pan, "C"), 0.0);
    EXPECT_EQ(read(pan, "?"), std::nullopt);
    EXPECT_EQ(to_text(pan, to_normalized(Parameter::DelayPan, -30.0)), "30L");

    auto distortion = make_parameter<SwitchParameter>(Parameter::DistortionOn, 1);
    EXPECT_EQ(read(distortion, "On"), 1.0);
    EXPECT_EQ(read(distortion, "off"), 0.0);
    EXPECT_EQ(read(distortion, "1"), 1.0);
    EXPECT_EQ(read(distortion, "5"), 1.0);
    EXPECT_EQ(read(distortion, "0"), 0.0);
    EXPECT_EQ(read(distortion, "abc"), std::nullopt);
    EXPECT_EQ(to_text(distortion, 1.0), "On");
    EXPECT_EQ(to_text(distortion, 0.0), "Off");

    auto mix = make_parameter<EffectParameter>(Parameter::Mix);
    EXPECT_NEAR(read(mix, "42 %").value_or(0.0), 42.0, 1e-9);
    EXPECT_EQ(read(mix, "nan"), std::nullopt);
    EXPECT_EQ(read(mix, ""), std::nullopt);
}

} // namespace
