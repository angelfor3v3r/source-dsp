#include "frame_timer.hpp"

// The other Windows headers need this one first.
// clang-format off
#include <Windows.h>
// clang-format on

#include <chrono>
#include <CommCtrl.h>
#include <dwmapi.h>
#include <functional>
#include <stop_token>
#include <thread>
#include <utility>

namespace source_dsp
{

namespace
{

constexpr UINT FRAME_MESSAGE = WM_APP;

// How long to wait when Windows can't say when the next frame is.
constexpr DWORD FALLBACK_MILLISECONDS = 10;

LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR timer)
{
    if (message == FRAME_MESSAGE)
    {
        ((FrameTimer *)timer)->show_frame();

        return 0;
    }

    return DefSubclassProc(window, message, wparam, lparam);
}

} // namespace

FrameTimer::FrameTimer(std::function<void(double)> on_frame) noexcept :
    m_on_frame{std::move(on_frame)}, m_window{CreateWindowEx(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr)}
{
    SetWindowSubclass(m_window, on_message, 0, (DWORD_PTR)this);
}

FrameTimer::~FrameTimer()
{
    if (m_thread.joinable())
    {
        // The thread sleeps while the timer is stopped, so wake it up to let it end.
        m_thread.request_stop();
        m_is_running.store(true);
        m_is_running.notify_one();
        m_thread.join();
    }

    RemoveWindowSubclass(m_window, on_message, 0);
    DestroyWindow(m_window);
}

void FrameTimer::start()
{
    if (m_is_running.load())
    {
        return;
    }

    m_last_frame = std::chrono::steady_clock::now();
    m_is_running.store(true);
    m_is_running.notify_one();
    if (!m_thread.joinable())
    {
        m_thread = std::jthread{[this](const std::stop_token &token) { wait_for_frames(token); }};
    }
}

void FrameTimer::stop() noexcept
{
    m_is_running.store(false);
}

void FrameTimer::show_frame()
{
    m_is_posted.store(false);

    // This can still arrive after a stop.
    if (m_is_running.load())
    {
        auto now     = std::chrono::steady_clock::now();
        auto seconds = std::chrono::duration<double>{now - m_last_frame}.count();
        m_last_frame = now;
        m_on_frame(seconds);
    }
}

void FrameTimer::wait_for_frames(const std::stop_token &token) noexcept
{
    for (;;)
    {
        m_is_running.wait(false);
        if (token.stop_requested())
        {
            return;
        }

        if (FAILED(DwmFlush()))
        {
            Sleep(FALLBACK_MILLISECONDS);
        }

        // Only one message waits at a time, so a busy window skips frames and doesn't fall behind.
        if (m_is_running.load() && !m_is_posted.exchange(true) && PostMessage(m_window, FRAME_MESSAGE, 0, 0) == FALSE)
        {
            m_is_posted.store(false);
        }
    }
}

} // namespace source_dsp
