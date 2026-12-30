#pragma once

#include <cstddef>
#include <cstdint>

// Everything that this plugin uses from inside Source 2's DLLs, in one place for when an update changes something. Only use a game's own name if it's
// in its files or in Valve's public SDK. Everything else gets our own name.
namespace source_dsp
{

// From `tier0.dll`.
class CUtlBuffer;
class KeyValues3;

// Only the type is named in the DLL.
struct KV3ID_t
{
    const char   *name{};
    std::uint64_t low{};
    std::uint64_t high{};
};

// Only the pointer to its text.
struct CUtlString
{
    char *m_pString{};
};

using CUtlBuffer_ConstructorFn = void (*)(CUtlBuffer *buffer, const void *data, std::int32_t size, std::int32_t flags);
using LoadKV3Fn = bool (*)(KeyValues3 *values, CUtlString *error, CUtlBuffer *buffer, const KV3ID_t &format, const char *name, std::uint32_t flags);
using LoadKV3FromJSONFn  = bool  (*)(KeyValues3 *values, CUtlString *error, const char *text, const char *name, std::uint32_t flags);
using SaveKV3AsJSONFn    = bool    (*)(const KeyValues3 *values, CUtlString *error, CUtlString *text);
using CUtlString_PurgeFn = void (*)(CUtlString *text);

// From `soundsystem.dll`. What the game says about one member of a class. This and the next struct have our own names.
struct SchemaField
{
    const char  *name{};
    void        *type{};
    std::int32_t offset{};
    std::uint8_t m_pad_00[12]{}; // 20
};

static_assert(sizeof(SchemaField) == 32);

// The start of what it says about a class.
struct SchemaClass
{
    std::uint8_t  m_pad_00[8]{}; // 0
    const char   *name{};
    std::uint8_t  m_pad_01[16]{}; // 16
    std::int32_t  size{};
    std::uint16_t field_count{};
    std::uint8_t  m_pad_02[10]{}; // 38
    SchemaField  *fields{};
};

static_assert(offsetof(SchemaClass, size) == 32 && offsetof(SchemaClass, fields) == 48);

// The base of every effect.
class CAudioProcessor;

// The rest have our own names. An effect reads this while it's created.
struct SoundFormat
{
    void        *graph{};
    std::int32_t channel_count = 2;
    std::uint8_t m_pad_00[76]{}; // 12
};

// Makes the effects that `soundsystem.dll` adds itself, like the convolution reverb. It only has functions.
struct CSoundsystemProcessorFactory
{
    void **vtable{};
};

// Every effect has a class for its settings, and this function in it makes the effect.
using CreateProcessorFn = CAudioProcessor *(*)(void *settings, CSoundsystemProcessorFactory *factory, SoundFormat *format);

constexpr std::uint16_t CREATE_PROCESSOR_INDEX = 5;

// These are in the effect itself.
using DestroyProcessorFn = void *(*)(CAudioProcessor *processor, std::uint32_t flags);
using ProcessFn          = void           (*)(CAudioProcessor *processor, const float *input, float *output, std::int32_t channel_count);
using ProcessSidechainFn = void  (*)(CAudioProcessor *processor, const float *input, std::int32_t channel_count);

constexpr std::uint16_t DESTROY_PROCESSOR_INDEX = 0;
constexpr std::uint16_t PROCESS_INDEX           = 1;
constexpr std::uint16_t PROCESS_SIDECHAIN_INDEX = 2;
constexpr std::uint16_t TAIL_FRAMES_INDEX       = 14;

// Gives a convolution reverb its recording. `convolver` is a part of the effect.
using LoadRecordingFn = void (*)(void *convolver, std::int32_t frame_count, std::uint32_t channel_count, const float *left, const float *right);

} // namespace source_dsp
