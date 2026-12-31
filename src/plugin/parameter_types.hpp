#pragma once

#include <pluginterfaces/base/fplatform.h>
#include <pluginterfaces/vst/vsttypes.h>
#include <public.sdk/source/vst/vstparameters.h>

#include <optional>
#include <string>

namespace source_dsp
{

// Shows the same values the processor uses. Automation can stop between two steps, and the SDK rounds those differently.
class EffectParameter : public Steinberg::Vst::RangeParameter
{
public:
    using RangeParameter::RangeParameter;

    Steinberg::Vst::ParamValue PLUGIN_API toPlain(Steinberg::Vst::ParamValue normalized) const override;
    Steinberg::Vst::ParamValue PLUGIN_API toNormalized(Steinberg::Vst::ParamValue plain) const override;
    bool PLUGIN_API                       fromString(const Steinberg::Vst::TChar *string, Steinberg::Vst::ParamValue &normalized) const override;

private:
    // Returns nothing if there's no number in it. The SDK takes that too, and moves the knob.
    virtual std::optional<double> read(const std::string &text) const;
};

// Shows steps and ticks like FL Studio does, so a quarter note is `4:00`.
class StepsParameter final : public EffectParameter
{
public:
    using EffectParameter::EffectParameter;

    void PLUGIN_API toString(Steinberg::Vst::ParamValue normalized, Steinberg::Vst::String128 string) const override;

private:
    // Takes `4:24` and also plain steps, such as `4.5`.
    std::optional<double> read(const std::string &text) const override;
};

// Shows a side instead of a sign, such as `30L`, and `C` for the center.
class PanParameter final : public EffectParameter
{
public:
    using EffectParameter::EffectParameter;

    void PLUGIN_API toString(Steinberg::Vst::ParamValue normalized, Steinberg::Vst::String128 string) const override;

private:
    // Takes `30L`, `C` and also plain numbers, such as `-30`.
    std::optional<double> read(const std::string &text) const override;
};

// Shows `On` and `Off`.
class SwitchParameter final : public EffectParameter
{
public:
    using EffectParameter::EffectParameter;

    void PLUGIN_API toString(Steinberg::Vst::ParamValue normalized, Steinberg::Vst::String128 string) const override;

private:
    // Takes those in any case, and also numbers. The SDK shows them too, but says that it could read them and then leaves the switch as it is.
    std::optional<double> read(const std::string &text) const override;
};

// Picks the same entry as the processor when automation stops between two.
class ListParameter final : public Steinberg::Vst::StringListParameter
{
public:
    using StringListParameter::StringListParameter;

    Steinberg::Vst::ParamValue PLUGIN_API toPlain(Steinberg::Vst::ParamValue normalized) const override;
};

} // namespace source_dsp
