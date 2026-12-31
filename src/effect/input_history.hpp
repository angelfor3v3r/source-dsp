#pragma once

#include "block.hpp"

#include <atomic>
#include <cstddef>
#include <vector>

namespace source_dsp
{

// The last few seconds of an effect's input. A new effect plays them before anyone hears it, so its echoes and reverb are already there when it fades
// in. Only one thread can call `push` and `clear`, but another one can read.
class InputHistory
{
public:
    // How far something new has gotten.
    struct Replay
    {
        std::size_t next{};
        bool        fades_in{};
    };

    // This allocates, so never call it on an audio thread.
    explicit InputHistory(std::size_t block_count) noexcept : m_blocks(block_count) {}

    void push(const Block &block) noexcept;

    // Forgets the old sound.
    void clear() noexcept { m_start.store(m_end.load()); }

    // Changes with every `clear` that had something to forget.
    auto start() const noexcept { return m_start.load(); }

    // Starts at most `block_count` blocks ago. If another thread is going to read them, keep a few more, since new ones replace the oldest.
    Replay replay(std::size_t block_count) const noexcept;

    // Whether there's no sound in the last `block_count` blocks. Only for the thread that calls `push`.
    bool is_silent(std::size_t block_count) const noexcept;

    // How many blocks it hasn't played yet.
    auto remaining(const Replay &replay) const noexcept { return m_end.load() - replay.next; }

    bool  is_done(const Replay &replay) const noexcept { return remaining(replay) == 0; }
    Block take(Replay &replay) const noexcept;

private:
    std::vector<Block> m_blocks{};

    // These count every block there ever was.
    std::atomic<std::size_t> m_start{};
    std::atomic<std::size_t> m_end{};
};

} // namespace source_dsp
