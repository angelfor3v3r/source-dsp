// Lets VST3 hosts find the plugin. They call this list of what's in the DLL a factory.

#include "controller.hpp"
#include "parameters.hpp"
#include "processor.hpp"
#include "version.hpp"

#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ipluginbase.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/vsttypes.h>
#include <public.sdk/source/main/pluginfactory.h>

BEGIN_FACTORY_DEF("angelfor3v3r", "https://github.com/angelfor3v3r", "")

DEF_CLASS2(
    INLINE_UID_FROM_FUID(source_dsp::PROCESSOR_UID),
    PClassInfo::kManyInstances,
    kVstAudioEffectClass,
    "Source DSP",
    Steinberg::Vst::kDistributable,
    Steinberg::Vst::PlugType::kFxReverb,
    source_dsp::VERSION_NUMBER,
    kVstVersionString,
    source_dsp::Processor::create
)

DEF_CLASS2(
    INLINE_UID_FROM_FUID(source_dsp::CONTROLLER_UID),
    PClassInfo::kManyInstances,
    kVstComponentControllerClass,
    "Source DSP Controller",
    0,
    "",
    source_dsp::VERSION_NUMBER,
    kVstVersionString,
    source_dsp::Controller::create
)

END_FACTORY
