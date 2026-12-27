#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <stop_token>
#include <thread>

struct HWND__;

namespace source_dsp
{

// Calls back once for every frame the screen shows, on the thread that made it. VSTGUI's timer can't do more than about 64 a second.
class FrameTimer
{
public:
    // The callback gets how many seconds passed since the last one.
    explicit FrameTimer(std::function<void(double)> on_frame) noexcept;
    ~FrameTimer();

    FrameTimer(const FrameTimer &)             = delete;
    FrameTimer &operator= (const FrameTimer &) = delete;

    bool is_running() const noexcept { return m_is_running.load(); }
    void start();
    void stop() noexcept;

    // Only for the timer's own window.
    void show_frame();

private:
    void wait_for_frames(const std::stop_token &token) noexcept;

    std::function<void(double)>           m_on_frame{};
    HWND__                               *m_window{};
    std::chrono::steady_clock::time_point m_last_frame{};
    std::atomic<bool>                     m_is_running{};
    std::atomic<bool>                     m_is_posted{};
    std::jthread                          m_thread{};
};

} // namespace source_dsp
