#pragma once

#include "engine.hpp"
#include "graph_file.hpp"
#include "library.hpp"
#include "preset_chain.hpp"
#include "recording.hpp"
#include "source2_types.hpp"
#include "utility.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace source_dsp
{

class Image64;

struct MixEffect
{
    ProcessorType type{};

    // The names of its classes contain this.
    std::string_view name{};

    // Where its settings go in `ProcessorValues`.
    std::array<std::string_view, std::tuple_size_v<ProcessorValues>> settings{};
};

inline constexpr auto MIX_EFFECTS = std::to_array<MixEffect>({
    {.type = ProcessorType::MixDelay,
     .name = "Delay",
     .settings =
         {"m_flDelay", "m_flDirectGain", "m_flDelayGain", "m_flFeedbackGain", "m_flWidth", "m_feedbackFilter.m_flCutoffFreq", "m_bEnableFilter"}},
    {.type = ProcessorType::MixDiffusor, .name = "Diffusor", .settings = {"m_flSize", "m_flComplexity", "m_flFeedback", "m_flOutputGain"}},
    {.type = ProcessorType::MixBoxverb,
     .name = "Boxverb",
     .settings =
         {"m_flSizeMax",
          "m_flSizeMin",
          "m_flComplexity",
          "m_bParallel",
          "m_flModDepth",
          "m_flModRate",
          "m_flWidth",
          "m_flHeight",
          "m_flDepth",
          "m_flFeedbackScale",
          "m_flFeedbackWidth",
          "m_flFeedbackHeight",
          "m_flFeedbackDepth",
          "m_flOutputGain",
          "m_flTaps",
          "m_filterType.m_flCutoffFreq"}},
    {.type = ProcessorType::MixFreeverb, .name = "Freeverb", .settings = {"m_flRoomSize", "m_flDamp", "m_flWidth", "m_flLateReflections"}},
    {.type = ProcessorType::MixPlateReverb,
     .name = "PlateReverb",
     .settings =
         {"m_flPrefilter",
          "m_flInputDiffusion1",
          "m_flInputDiffusion2",
          "m_flDecay",
          "m_flDamp",
          "m_flFeedbackDiffusion1",
          "m_flFeedbackDiffusion2"}},
    {.type = ProcessorType::MixFilter, .name = "Filter", .settings = {"m_fldbGain", "m_flCutoffFreq", "m_flQ", "m_nFilterType"}},
    {.type = ProcessorType::MixBoxverb2,
     .name = "Boxverb2",
     .settings =
         {"m_flSizeMax",
          "m_flSizeMin",
          "m_flComplexity",
          "m_bParallel",
          "m_flModDepth",
          "m_flModRate",
          "m_flWidth",
          "m_flHeight",
          "m_flDepth",
          "m_flFeedbackScale",
          "m_flFeedbackWidth",
          "m_flFeedbackHeight",
          "m_flFeedbackDepth",
          "m_flOutputGain",
          "m_flTaps",
          "m_filterType.m_flCutoffFreq"}},
    {.type = ProcessorType::MixShaper, .name = "Shaper", .settings = {"m_fldbDrive", "m_fldbOutputGain", "m_flWetMix"}},
    {.type = ProcessorType::MixCompressor,
     .name = "DynamicsCompressor",
     .settings =
         {"m_fldbCompressionThreshold",
          "m_flCompressionRatio",
          "m_flAttackTimeMS",
          "m_flReleaseTimeMS",
          "m_fldbKneeWidth",
          "m_fldbOutputGain",
          "m_flWetMix"}},
    {.type = ProcessorType::MixDynamics,
     .name = "Dynamics",
     .settings =
         {"m_fldbNoiseGateThreshold",
          "m_fldbCompressionThreshold",
          "m_flRatio",
          "m_fldbLimiterThreshold",
          "m_flAttackTimeMS",
          "m_flReleaseTimeMS",
          "m_fldbGain",
          "m_flWetMix",
          "m_flLimiterRatio"}},
    {.type     = ProcessorType::MixAutoFilter,
     .name     = "AutoFilter",
     .settings = {"m_filter.m_flCutoffFreq", "m_filter.m_flQ", "m_flLFOAmount", "m_flLFORate", "m_flEnvelopeAmount"}},
    {.type = ProcessorType::MixModulatedDelay,
     .name = "ModDelay",
     .settings =
         {"m_flDelay",
          "m_flFeedbackGain",
          "m_flOutputGain",
          "m_flModRate",
          "m_flModDepth",
          "m_feedbackFilter.m_flCutoffFreq",
          "m_feedbackFilter.m_flQ"}},
    {.type = ProcessorType::MixOscillator, .name = "Osc", .settings = {"m_freq", "oscType"}},
    {.type = ProcessorType::MixEqualizer,
     .name = "EQ8",
     .settings =
         {"m_stages.0.m_fldbGain",
          "m_stages.1.m_fldbGain",
          "m_stages.2.m_fldbGain",
          "m_stages.3.m_fldbGain",
          "m_stages.4.m_fldbGain",
          "m_stages.5.m_fldbGain",
          "m_stages.6.m_fldbGain",
          "m_stages.7.m_fldbGain",
          "m_stages.0.m_bEnabled",
          "m_stages.1.m_bEnabled",
          "m_stages.2.m_bEnabled",
          "m_stages.3.m_bEnabled",
          "m_stages.4.m_bEnabled",
          "m_stages.5.m_bEnabled",
          "m_stages.6.m_bEnabled",
          "m_stages.7.m_bEnabled"}},
    {.type     = ProcessorType::MixConvolution,
     .name     = "Convolution",
     .settings = {"m_fldbGain", "m_flPreDelayMS", "m_flWetMix", "m_fldbLow", "m_fldbMid", "m_fldbHigh", "m_flLowCutoffFreq", "m_flHighCutoffFreq"}},
    {.type     = ProcessorType::MixFlanger,
     .name     = "Flanger",
     .settings = {"m_flDelay", "m_flModRate", "m_flModDepth", "m_flFeedbackGain", "m_flFeedforwardGain", "m_flOutputGain", "m_bPhaseInvert"}},
    {.type     = ProcessorType::MixDynamics3Band,
     .name     = "Dynamics3Band",
     .settings = {
         "m_flLowCutoffFreq",
         "m_flHighCutoffFreq",
         "m_fldbGainOutput",
         "m_flDepth",
         "m_bandDesc.0.m_fldbThresholdAbove",
         "m_bandDesc.1.m_fldbThresholdAbove",
         "m_bandDesc.2.m_fldbThresholdAbove",
         "m_bandDesc.0.m_flRatioAbove",
         "m_bandDesc.1.m_flRatioAbove",
         "m_bandDesc.2.m_flRatioAbove",
         "m_bandDesc.0.m_fldbGainOutput",
         "m_bandDesc.1.m_fldbGainOutput",
         "m_bandDesc.2.m_fldbGainOutput",
         "m_bandDesc.0.m_bEnable",
         "m_bandDesc.1.m_bEnable",
         "m_bandDesc.2.m_bEnable"
     }},
});

// A graph in the way the game's effects take it.
struct MixGraph
{
    EnginePreset effects{};

    // Each effect's whole settings struct, as the game lays it out. `create` puts its `values` over it.
    std::vector<std::vector<std::byte>> settings{};

    // How much of each effect is in its output.
    std::vector<float> mixes{};

    // Null for everything except convolution reverbs.
    std::vector<std::shared_ptr<Recording>> recordings{};

    std::vector<MixStep> steps{};
    std::int32_t         channel_count{};

    // The game plays a reverb next to the sound, so its graph is only the reverb. This adds the sound.
    bool adds_input{};
};

// Plays the effects of a `MixGraph`.
class MixChain final : public PresetChain
{
public:
    explicit MixChain(std::uint32_t seed) : m_random{seed} {}
    ~MixChain() override;

    void process(std::span<StereoSample, FRAME_COUNT> frames) override;
    void restart_random(std::uint32_t seed) override { m_random.restart(seed); }

private:
    friend class VMix;

    // The left side, then the right. With one channel, only the first half is used.
    using Buffer = std::array<float, 2 * FRAME_COUNT>;

    struct Processor
    {
        // Null when it's off.
        CAudioProcessor *object{};

        float mix{};
    };

    void run_effect(const MixStep &step, std::int32_t channel_count);

    alignas(16) std::array<Buffer, MIX_BUFFER_COUNT> m_buffers{};
    std::vector<Processor> m_processors{};

    // Added effects that run before all of the preset's own ones, and after them. These change everything that plays, including the normal sound next
    // to a reverb.
    std::vector<std::uint8_t> m_first{};
    std::vector<std::uint8_t> m_last{};

    // The preset's own effects, and the added ones between them.
    std::vector<MixStep> m_steps{};

    std::int32_t m_channel_count{};
    bool         m_adds_input{};

    // For modulation.
    Random m_random;
};

// The effects in Source 2's `soundsystem.dll`, running outside the game. They keep nothing in globals, so different threads can use one of these.
class VMix
{
    struct Key
    {
        explicit Key() = default;
    };

public:
    explicit VMix(Key) noexcept {}

    // `bin_directory` holds the game's `soundsystem.dll` and `tier0.dll`. This is slow and allocates, so never call it on an audio thread.
    [[nodiscard]] static std::expected<std::shared_ptr<VMix>, std::string> load(const std::filesystem::path &bin_directory);

    // Returns nothing if the graph has an effect or a setting that this plugin doesn't know. Only one thread can use this at a time.
    std::optional<MixGraph> prepare(const Graph &graph);

    // `values` replaces the graph's own. Chains can't outlive this.
    std::unique_ptr<MixChain> create(const MixGraph &graph, const PresetValues &values, std::uint32_t seed) const;

    // Plays a graph and returns false if it crashes, or if it gets louder and louder.
    bool try_graph(const MixGraph &graph, const PresetValues &values, std::span<StereoSample> frames) const;

private:
    struct Setting
    {
        std::size_t offset{};
        bool        is_float{};
    };

    struct Class
    {
        void             **vtable{};
        std::size_t        size{};
        std::size_t        settings_offset{};
        const SchemaClass *settings_class{};

        // In the order of `ProcessorValues`.
        std::vector<Setting> settings{};
    };

    SchemaClass                *find_class(std::string_view name);
    std::optional<std::size_t>  find_offset(const SchemaClass *info, std::string_view setting);
    std::optional<std::uint8_t> find_choice(std::string_view name);

    // Finds what convolution reverbs need. Without it, `prepare` returns nothing for them.
    void find_convolver(Image64 &image);

    Library                               m_library{};
    std::array<Class, MIX_EFFECTS.size()> m_classes{};
    LoadRecordingFn                       m_load_recording{};

    // What was found so far, since each search goes over the whole DLL and most graphs need the same ones.
    std::map<std::string, SchemaClass *, std::less<>> m_schema_classes{};
    std::map<std::string, std::uint8_t, std::less<>>  m_choices{};

    // Both are counted from the start of the effect.
    std::size_t m_convolver_offset{};
    std::size_t m_tail_blocks_offset{};

    void **m_factory_vtable{};
};

} // namespace source_dsp
