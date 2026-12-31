#pragma once

#include "library.hpp"
#include "source_types.hpp"
#include "utility.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace source_dsp
{

constexpr std::int32_t ENGINE_SAMPLE_RATE = 44100;

// The engine's mix format. Samples use the 16-bit range but have room above it.
struct StereoSample
{
    bool operator== (const StereoSample &) const = default;

    std::int32_t left{};
    std::int32_t right{};
};

// A host's 1.0 is this much in a `StereoSample`.
constexpr auto SAMPLE_SCALE = 32768.0f;

// Where a sound is in the game, as seen from the player.
struct SoundPosition
{
    // 0 is in front and 90 is to the right.
    float degrees{};

    // In game units, which are an inch each.
    float distance{};

    // How loud the sound is in the game. Louder ones carry further.
    float decibels{};

    // The game places sounds differently on headphones.
    bool has_headphones{};
};

struct StereoVolume
{
    float left{};
    float right{};
};

// Every kind of effect. The first group is the Source engine's, with the numbers it uses for them. The other groups have our own numbers.
enum class ProcessorType : std::int32_t
{
    None = 0,
    Delay,
    Reverb,
    Filter,
    Chorus,
    Pitch,
    Envelope,
    Oscillator,
    Gate,
    ModulatedDelay,
    Diffusor,
    Distortion,

    // Source 2's effects, which `VMix` plays instead of the engine.
    MixDelay = 100,
    MixDiffusor,
    MixBoxverb,
    MixFreeverb,
    MixPlateReverb,
    MixFilter,
    MixBoxverb2,
    MixShaper,
    MixCompressor,
    MixDynamics,
    MixAutoFilter,
    MixModulatedDelay,
    MixOscillator,
    MixEqualizer,
    MixConvolution,
    MixFlanger,
    MixDynamics3Band,

    // The parts of Half-Life's rooms, which `RoomChain` plays instead of the engine.
    RoomLowpass = 200,
    RoomWobble,
    RoomReverb,
    RoomDelay,
    RoomStereo,
};

// The place of the value for how much a `Reverb` moves its delays.
constexpr std::size_t REVERB_WOBBLE = 7;

constexpr std::size_t MAX_PROCESSOR_COUNT = 6;

using ProcessorValues = std::array<float, 16>;

// Which effect runs first, second and so on. These are places in the preset, so an effect keeps its place when it moves.
using ProcessorOrder = std::array<std::uint8_t, MAX_PROCESSOR_COUNT>;

constexpr ProcessorOrder DEFAULT_PROCESSOR_ORDER{0, 1, 2, 3, 4, 5};

static_assert(DEFAULT_PROCESSOR_ORDER.back() == MAX_PROCESSOR_COUNT - 1);

// What can be changed about each effect in a preset.
struct PresetValues
{
    std::array<ProcessorValues, MAX_PROCESSOR_COUNT> processors{};
    std::array<bool, MAX_PROCESSOR_COUNT>            is_off{};

    // Effects that were added in places that the preset doesn't use.
    std::array<ProcessorType, MAX_PROCESSOR_COUNT> added{};

    ProcessorOrder order = DEFAULT_PROCESSOR_ORDER;

    bool operator== (const PresetValues &) const = default;
};

// An effect that can be added to a preset. Its values come from one of the game's own presets.
struct AddableEffect
{
    ProcessorType   type{};
    ProcessorValues values{};

    // Only Source 2's effects need these. `MixGraph` has the ones for a preset's own effects.
    std::vector<std::byte> settings{};
    float                  mix = 1.0f;
};

// The effects in a preset.
struct EnginePreset
{
    std::array<ProcessorType, MAX_PROCESSOR_COUNT> types{};
    PresetValues                                   values{};

    // How many effects it can have, added ones included.
    std::size_t limit{};

    // Whether it can only have one of each effect, like Half-Life's rooms.
    bool is_one_of_each{};

    // Whether its effects can run in another order. That only works if they run one after another, and Half-Life's rooms have a fixed order.
    bool can_reorder{};

    // What can be added. Null if there's nothing.
    std::shared_ptr<std::vector<AddableEffect>> additions{};

    // Returns `nullptr` if the engine doesn't have this effect.
    AddableEffect *find_addition(ProcessorType type) const noexcept;

    // Whether there's room for this effect, and it's allowed here.
    bool can_add(ProcessorType type) const noexcept;

    // Adds an effect at `wanted_place`, or in the first free place if that one is taken. Returns its place, or nothing if it can't be added.
    std::optional<std::size_t> add(ProcessorType type, std::size_t wanted_place = 0) noexcept;

    // Returns the preset with changed values, including the effects they add.
    EnginePreset with(const PresetValues &changed) const noexcept;

    // True if it has no effects, or if they're all off.
    bool is_empty() const noexcept;
};

// The DSP of a Source `engine.dll`, running outside the game.
//
// The engine keeps all DSP state in globals, so every `Engine` loads its own copy of the DLL. Different engines can run on different threads at once.
// One engine must stay on one thread at a time, except for `upsample`, which only uses its arguments.
class Engine
{
    // Only `load` can make one of these, so only it can call the constructor.
    struct Key
    {
        explicit Key() = default;
    };

public:
    explicit Engine(Key) noexcept {}

    // `bin_directory` holds the 64-bit `engine.dll`, and `preset_files` are the texts of `dsp_presets.txt` files. The presets are numbered in order,
    // and each file goes on where the one before it stopped. This is slow and allocates, so never call it on an audio thread.
    [[nodiscard]] static std::expected<std::unique_ptr<Engine>, std::string>
    load(const std::filesystem::path &bin_directory, const std::vector<std::string> &preset_files);

    ~Engine();

    Engine(const Engine &)             = delete;
    Engine &operator= (const Engine &) = delete;

    auto preset_count() const noexcept { return m_preset_count; }

    // Returns a stereo DSP slot, or -1 if there's no room for both channels. That's fine to use, but it doesn't change the sound. The engine can also
    // crash when it runs out of delays and filters. The heaviest presets only fit twice in stereo.
    [[nodiscard]] std::int32_t allocate(std::int32_t preset);

    void release(std::int32_t slot);

    // Returns whether this engine's slots are like the ones that `copy_sound` knows. This starts some of the presets, so they all have to work.
    [[nodiscard]] bool knows_slots();

    // Copies the echoes and tails of a slot to another one, `volume` times as loud. Oscillators and choruses go on from where they are. For each
    // effect of the new slot, `sources` has its place in the old one, and effects that weren't in there keep their own sound. With `has_replayed`,
    // the new slot has already played the newest input, and only gets the echoes from before. Returns false if there's nothing long enough to copy.
    // Filters, diffusors and pitch shifters alone don't count, since a second of old input is all they need to sound right.
    bool copy_sound(std::int32_t old_slot, std::int32_t new_slot, const ProcessorOrder &sources, float volume, bool has_replayed = false) noexcept;

    // Returns whether a copied sound fits exactly in another slot, because it has the same effects and delays. `sources` works like in `copy_sound`.
    bool fits_exactly(std::int32_t old_slot, std::int32_t new_slot, const ProcessorOrder &sources) const noexcept;

    // Fades the sound inside of the effects of two slots like that. Otherwise, a changed value makes a jump in there, which is heard once it comes
    // back out. Call it after each block of the fade, with how much of the fade is done before and after that block. `volume` works like in
    // `copy_sound`.
    void fade_sound(std::int32_t old_slot, std::int32_t new_slot, float volume, std::int32_t frame_count, float start, float end) noexcept;

    // Changes a preset in the loaded file. A slot copies its preset when it starts, so slots already using it keep their sound.
    void set_parameter(std::int32_t preset, std::int32_t processor, std::int32_t parameter, float value) noexcept;

    // These are for a whole preset at once. If all of its effects are off, play preset 0 instead, which changes nothing.
    EnginePreset read_preset(std::int32_t preset) const noexcept;
    void         write_preset(std::int32_t preset, const EnginePreset &effects) noexcept;

    void process(std::int32_t slot, std::span<StereoSample> frames);

    // Plays a preset while a second slot has it too, like when one fades into another. Returns false if it doesn't fit or crashes the engine. Don't
    // use the engine after that.
    bool try_preset(std::int32_t preset, std::span<StereoSample> frames);

    // The last samples of the previous call.
    using UpsampleMemory = std::array<StereoSample, 3>;

    // Doubles the sample rate like the game does for its 11.025 and 22.05 kHz sounds. The first half of `frames` is the input, and all of it is the
    // output.
    void upsample(std::span<StereoSample> frames, UpsampleMemory &memory);

    // Returns how loud the game would play a mono sound on each side.
    StereoVolume volume_at(const SoundPosition &position);

    // Returns how much of a sound the game would send through a room's preset. The rest of it stays dry. Every preset has its own numbers for this.
    // Sounds get more of the room when they're further away, and less when they're quiet.
    float room_level(std::int32_t preset, const SoundPosition &position) const noexcept;

    // Restarts the random modulation that some presets use.
    void restart_random(std::uint32_t seed = DEFAULT_SEED) { m_random.restart(seed); }

private:
    // Stands in for the game's file system. The engine only uses the second vtable.
    struct FileSystem
    {
        void       **base_vtable{};
        void       **vtable{};
        std::string *presets{};
    };

    // Stands in for the game's audio device when it places sounds. Every function in the vtable returns 1.
    struct SpeakerDevice
    {
        void       **vtable{};
        std::uint8_t m_pad_00[8]{}; // 8
        std::int32_t channel_count = 2;
        std::uint8_t m_pad_01[9]{}; // 20
        bool         has_headphones{};
        std::uint8_t m_pad_02[34]{}; // 30
    };

    std::expected<void, std::string> initialize(const std::filesystem::path &bin_directory, const std::vector<std::string> &preset_files);

    static bool
    read_file(void *self, const char *name, const char *path_id, void *buffer, std::int32_t max_bytes, std::int32_t start, void *allocator);

    Library       m_library{};
    std::string   m_presets{};
    FileSystem    m_file_system{};
    SpeakerDevice m_speaker_device{};
    std::int32_t  m_preset_count{};
    bool          m_has_crashed{};
    PresetEntry  *m_preset_table{};
    DspSlot      *m_slots{};

    ShutDownFn          m_shut_down{};
    AllocateDspFn       m_allocate{};
    ReleaseDspFn        m_release{};
    ProcessDspFn        m_process{};
    UpsampleFn          m_upsample{};
    GetDistanceGainFn   m_get_distance_gain{};
    GetSpeakerVolumesFn m_get_speaker_volumes{};

    Random m_random{};
};

} // namespace source_dsp
