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
    std::uint8_t          m_pad_00[52]{}; // 68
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
