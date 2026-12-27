#pragma once

#include "engine.hpp"
#include "goldsrc_helper/protocol.hpp"
#include "room_code.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <utility>

namespace source_dsp
{

struct HandleCloser
{
    void operator() (void *handle) const noexcept;
};

using Handle = std::unique_ptr<void, HandleCloser>;

struct ViewCloser
{
    void operator() (RoomExchange *view) const noexcept;
};

// Deletes the file at the end.
class TemporaryFile
{
public:
    TemporaryFile() = default;
    explicit TemporaryFile(std::filesystem::path path) noexcept : m_path{std::move(path)} {}
    ~TemporaryFile();

    TemporaryFile(TemporaryFile &&other) noexcept : m_path{std::exchange(other.m_path, {})} {}
    TemporaryFile &operator= (TemporaryFile &&other) noexcept;

    auto &path() const noexcept { return m_path; }

private:
    std::filesystem::path m_path{};
};

// Half-Life's room effects, running in a helper program. If that crashes, the host doesn't.
class RoomProcess
{
    struct Key
    {
        explicit Key() = default;
    };

public:
    static constexpr std::size_t FRAME_COUNT = RoomExchange::FRAME_COUNT;

    explicit RoomProcess(Key) noexcept {}
    ~RoomProcess();

    RoomProcess(const RoomProcess &)             = delete;
    RoomProcess &operator= (const RoomProcess &) = delete;

    // Starts over from silence. These wait for the helper, which takes less than a millisecond, and return false once it's gone.
    bool reset(const RoomValues &values, std::uint32_t seed) noexcept;
    bool restart_random(std::uint32_t seed) noexcept;
    bool process(std::span<StereoSample, FRAME_COUNT> frames) noexcept;

    bool is_broken() const noexcept { return m_is_broken; }

private:
    friend class RoomLibrary;

    bool send(RoomRequest request, std::uint32_t timeout_milliseconds) noexcept;

    Handle                                    m_memory{};
    std::unique_ptr<RoomExchange, ViewCloser> m_exchange{};
    Handle                                    m_request_event{};
    Handle                                    m_done_event{};
    Handle                                    m_job{};
    Handle                                    m_process{};
    bool                                      m_is_broken{};
};

// Half-Life's `hw.dll` and the helper program that can load it.
class RoomLibrary
{
    struct Key
    {
        explicit Key() = default;
    };

public:
    explicit RoomLibrary(Key) noexcept {}

    // This and `start` are slow and allocate, so never call them on an audio thread.
    [[nodiscard]] static std::expected<std::shared_ptr<RoomLibrary>, std::string> load(const std::filesystem::path &game_directory);

    auto &rooms() const noexcept { return m_code.rooms; }

    [[nodiscard]] std::expected<std::unique_ptr<RoomProcess>, std::string> start() const;

private:
    std::filesystem::path m_game_directory{};
    RoomCode              m_code{};
    TemporaryFile         m_library_copy{};
    TemporaryFile         m_helper{};
};

} // namespace source_dsp
