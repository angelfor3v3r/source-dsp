#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// Everything that this plugin uses from inside Source's DLLs, in one place for when an update changes something. Only use a game's own name if it's
// in its files, in Valve's public SDK or in the public CELT library. Everything else gets our own name.
namespace source_dsp
{

struct StereoSample;

// From `engine.dll`.
using InitializeDspFn = void       (*)(bool load_presets);
using AllocateDspFn   = std::int32_t (*)(std::int32_t preset, float fade_seconds, std::int32_t channel_count);
using ReleaseDspFn    = void          (*)(std::int32_t slot);
using ProcessDspFn    = void          (*)(std::int32_t slot, StereoSample *front, StereoSample *rear, StereoSample *center, std::int32_t frame_count);

// `distance_multiplier` is higher for quieter sounds.
using GetDistanceGainFn = float (*)(float gain, float distance_multiplier, float distance);

// `ShutDownFn` undoes `InitializeDspFn`.
using ShutDownFn = void (*)(bool free_presets);
using UpsampleFn = void (*)(std::int32_t frame_count, StereoSample *frames, StereoSample *memory, std::int32_t memory_size, std::int32_t filter);

// Fills in the volume of six speakers, starting with the front left and right. `mono` spreads the sound over all of them.
using GetSpeakerVolumesFn = void (*)(float *volumes, std::int32_t volume, const float *direction, float gain, float mono, std::int32_t channel_type);

// An effect in the engine's parsed `dsp_presets.txt`. This and the next struct have our own names.
struct ProcessorEntry
{
    std::int32_t          type{};
    std::array<float, 16> params{};
    std::uint8_t          m_pad_00[44]{}; // 68

    // What it remembers while it plays. Every type has its own struct for this.
    std::byte *state{};
};

// A preset in there. Half-Life: Alyx still has the names of the members in its `soundstacks_mixgraph.vmix_c`.
struct PresetEntry
{
    // The engine always has room for this many, which can be less than `MAX_PROCESSOR_COUNT`.
    static constexpr std::size_t PROCESSOR_COUNT = 5;

    std::int32_t                                type{};
    std::int32_t                                processor_count{};
    std::array<ProcessorEntry, PROCESSOR_COUNT> processors{};
    float                                       mix_min{};
    float                                       mix_max{};
    float                                       db_min{};
    float                                       db_mixdrop{};
    float                                       duration{};
    float                                       fade{};
    std::uint8_t                                m_pad_00[36]{}; // 632
    std::int32_t                                is_used{};
};

static_assert(sizeof(PresetEntry) == 672);

// The engine's slots, and the parts of a playing effect that hold its sound. These have our own names.
struct DspSlot
{
    std::uint8_t m_pad_00[4]{}; // 0
    std::int32_t channel_count{};

    // One for each channel.
    std::array<PresetEntry *, 5> presets{};

    std::uint8_t m_pad_01[112]{}; // 48
};

static_assert(sizeof(DspSlot) == 160);

struct FilterState
{
    std::uint8_t m_pad_00[60]{}; // 0

    // 4096 is 1.
    std::int32_t feedback{};

    std::uint8_t                 m_pad_01[44]{}; // 64
    std::array<std::int32_t, 13> samples{};
    std::uint8_t                 m_pad_02[16]{}; // 160

    // For steeper filters, which run up to four in a row.
    std::array<FilterState *, 3> next{};
};

static_assert(sizeof(FilterState) == 200 && offsetof(FilterState, samples) == 108 && offsetof(FilterState, next) == 176);

struct DelayLine
{
    std::uint8_t m_pad_00[8]{}; // 0

    // `samples` has room for one more.
    std::int32_t length{};

    // A line with a moving delay fades from `old_delay` to `delay`. 4096 in `delay_mix` is all of the new one.
    std::int32_t old_delay{};
    std::int32_t delay{};
    std::int32_t delay_mix{};
    std::uint8_t m_pad_01[32]{}; // 24

    // Where the next sample goes. This moves backwards, so older samples come after it.
    std::int32_t *position{};
    std::int32_t *samples{};
    std::uint8_t  m_pad_02[8]{}; // 72
    FilterState  *filter{};
};

static_assert(sizeof(DelayLine) == 88 && offsetof(DelayLine, position) == 56 && offsetof(DelayLine, filter) == 80);

// What a pitch shifter keeps. It fills one line with input, and meanwhile plays a copy of the last one that it stretched.
struct PitchState
{
    std::uint8_t  m_pad_00[8]{}; // 0
    DelayLine    *lines[2]{};
    std::int32_t *input{};
    std::int32_t *output{};
    std::int32_t  input_length{};
    std::int32_t  output_length{};
    std::uint8_t  m_pad_01[12]{}; // 48
    std::int32_t  input_position{};

    // How many samples of `output` it plays for each one of the input, times `ONE`.
    std::int32_t speed{};

    // `output_position` is a whole number, and this is the rest of it, times `ONE`.
    std::int32_t output_fraction{};
    std::int32_t output_position{};
    std::uint8_t m_pad_02[20]{}; // 76

    static constexpr std::int64_t ONE = 1 << 20;
};

static_assert(sizeof(PitchState) == 96 && offsetof(PitchState, input_position) == 60 && offsetof(PitchState, output_position) == 72);

// Moves to another random delay each time `countdown` gets to 0.
struct ModulatedDelayState
{
    std::uint8_t m_pad_00[1]{}; // 0
    bool         is_moving{};
    std::uint8_t m_pad_01[6]{}; // 2
    DelayLine   *line{};
    std::uint8_t m_pad_02[4]{}; // 16
    std::int32_t interval{};
    std::int32_t countdown{};
    std::uint8_t m_pad_03[4]{}; // 28

    // How far it is on its way to the new delay.
    std::array<std::uint8_t, 48> progress{};
};

static_assert(sizeof(ModulatedDelayState) == 80 && offsetof(ModulatedDelayState, interval) == 20);

struct OscillatorState;

// Its oscillator moves the delay, instead of a countdown.
struct ChorusState
{
    std::uint8_t         m_pad_00[8]{}; // 0
    ModulatedDelayState *delay{};
    OscillatorState     *oscillator{};
};

static_assert(sizeof(ChorusState) == 24);

struct ReverbState
{
    std::uint8_t                m_pad_00[24]{}; // 0
    std::array<DelayLine *, 12> lines{};
};

static_assert(sizeof(ReverbState) == 120);

// The most delay lines that an effect has, which is a diffusor's.
constexpr std::size_t MAX_DELAY_LINES = 16;

struct DiffusorState
{
    std::uint8_t                             m_pad_00[72]{}; // 0
    std::array<DelayLine *, MAX_DELAY_LINES> lines{};
};

static_assert(offsetof(DiffusorState, lines) == 72);

// An oscillator plays a table with one turn of its wave. Every wave has a table of the same length.
struct OscillatorState
{
    std::uint8_t  m_pad_00[8]{}; // 0
    std::int32_t *wave{};
    std::uint8_t  m_pad_01[12]{}; // 16

    // `position` is a whole number, and this is the rest of it.
    std::int32_t fraction{};
    std::int32_t position{};
    std::int32_t length{};
};

static_assert(sizeof(OscillatorState) == 40 && offsetof(OscillatorState, position) == 32);

// The start of a `CUtlBuffer`, which holds a file.
struct CUtlMemory
{
    void        *m_pMemory{};
    std::int32_t m_nAllocationCount{};
    std::int32_t m_nGrowSize{};
};

// From `vaudio_celt.dll`, with the names from the public CELT 0.11 library.
struct CELTMode;
struct CELTEncoder;
struct CELTDecoder;

using celt_mode_createFn           = CELTMode              *(*)(std::int32_t sample_rate, std::int32_t frame_count, std::int32_t *error);
using celt_encoder_create_customFn = CELTEncoder *(*)(const CELTMode *mode, std::int32_t channel_count, std::int32_t *error);
using celt_decoder_create_customFn = CELTDecoder *(*)(const CELTMode *mode, std::int32_t channel_count, std::int32_t *error);
using celt_encoder_init_customFn   = std::int32_t   (*)(CELTEncoder *encoder, const CELTMode *mode, std::int32_t channel_count, std::int32_t *error);
using celt_decoder_init_customFn   = std::int32_t   (*)(CELTDecoder *decoder, const CELTMode *mode, std::int32_t channel_count, std::int32_t *error);
using celt_encoder_destroyFn       = void               (*)(CELTEncoder *encoder);
using celt_decoder_destroyFn       = void               (*)(CELTDecoder *decoder);
using celt_encodeFn =
    std::int32_t (*)(CELTEncoder *encoder, const std::int16_t *samples, std::int32_t frame_count, std::uint8_t *packet, std::int32_t byte_count);
using celt_decodeFn =
    std::int32_t (*)(CELTDecoder *decoder, const std::uint8_t *packet, std::int32_t byte_count, std::int16_t *samples, std::int32_t frame_count);

// Every DLL with interfaces has this one. The functions in the classes below have to stay in the DLLs' order.
using CreateInterfaceFn = void *(*)(const char *name, std::int32_t *return_code);

// From `vaudio_speex.dll`, which has the class name. Its functions have our own names.
class IVoiceCodec
{
public:
    virtual ~IVoiceCodec() = default;

    virtual bool         initialize(std::int32_t quality)                                                                             = 0;
    virtual void         release()                                                                                                    = 0;
    virtual std::int32_t compress(const char *samples, std::int32_t frame_count, char *packet, std::int32_t max_bytes, bool is_final) = 0;
    virtual std::int32_t decompress(const char *packet, std::int32_t byte_count, char *samples, std::int32_t max_bytes)               = 0;
    virtual bool         reset()                                                                                                      = 0;
};

// From `vaudio_minimp3.dll`.
constexpr auto VAUDIO_INTERFACE_VERSION = "VAudio002";

// The decoder asks this for the file. It returns how many bytes it gave.
class IAudioStreamEvent
{
public:
    virtual std::int32_t StreamRequestData(void *buffer, std::int32_t byte_count, std::int32_t offset) = 0;

protected:
    ~IAudioStreamEvent() = default;
};

class IAudioStream
{
public:
    virtual ~IAudioStream() = default;

    virtual std::int32_t Decode(void *buffer, std::uint32_t byte_count) = 0;

    // This DLL returns the bitrate here. Its samples always have 16 bits.
    virtual std::int32_t GetOutputBits() = 0;

    virtual std::int32_t  GetOutputRate()                     = 0;
    virtual std::int32_t  GetOutputChannels()                 = 0;
    virtual std::uint32_t GetPosition()                       = 0;
    virtual void          SetPosition(std::uint32_t position) = 0;
};

class IVAudio
{
public:
    virtual ~IVAudio() = default;

    virtual IAudioStream *CreateMP3StreamDecoder(IAudioStreamEvent *event_handler) = 0;
    virtual void          DestroyMP3StreamDecoder(IAudioStream *decoder)           = 0;
};

} // namespace source_dsp
