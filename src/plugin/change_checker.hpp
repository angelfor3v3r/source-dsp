#pragma once

#include "parameters.hpp"

#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace source_dsp
{

// Checks changed presets on its own thread. That plays up to 2 seconds of sound, so the host's window would lag while a knob moves.
class ChangeChecker
{
public:
    // Calls `check` on the new thread. Only the newest change of a preset gets there if there are more while it's busy.
    explicit ChangeChecker(std::function<void(const PresetChange &)> check);
    ~ChangeChecker();

    ChangeChecker(const ChangeChecker &)             = delete;
    ChangeChecker &operator= (const ChangeChecker &) = delete;

    void add(const PresetChange &change);
    bool is_done();

    // Waits until every change is checked.
    void wait();

private:
    void run();

    std::function<void(const PresetChange &)> m_check{};
    std::mutex                                m_mutex{};
    std::condition_variable                   m_wake{};
    std::condition_variable                   m_done{};
    std::vector<PresetChange>                 m_changes{};
    bool                                      m_is_checking{};
    bool                                      m_is_closing{};
    std::thread                               m_thread{};
};

} // namespace source_dsp
