#pragma once

#include "spectrum.hpp"

#include <vstgui/lib/cbitmap.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/vstguibase.h>
#include <vstgui/lib/vstguifwd.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace source_dsp
{

// The number is saved for the Windows user, so only add new ones at the end.
enum class DisplayMode : std::uint8_t
{
    Spectrogram = 0,
    Spectrum,
    Oscilloscope,
    Vectorscope,
    Off,
};

struct Theme;

// Shows the sound that comes out of the plugin.
class DisplayView final : public VSTGUI::CView
{
public:
    explicit DisplayView(const Theme &theme);

    void set_mode(DisplayMode mode);
    void push(std::span<const StereoFrame> frames, double sample_rate);

    void draw(VSTGUI::CDrawContext *context) override;

private:
    // Enough for the largest analysis, and for finding where a wave starts on the oscilloscope.
    static constexpr std::size_t HISTORY_FRAMES = Spectrum::MAX_FRAMES;

    void add_column();
    void update_bars(double seconds);

    // The pixels unlock when this returns, and the bitmap can only be drawn after that.
    void update_bitmap(std::size_t width, std::size_t height);

    void draw_spectrogram(VSTGUI::CDrawContext *context);
    void draw_spectrum(VSTGUI::CDrawContext *context);
    void draw_oscilloscope(VSTGUI::CDrawContext *context);

    // Mono is a vertical line, and a sound on only one side leans that way.
    void draw_vectorscope(VSTGUI::CDrawContext *context);

    const Theme &m_theme;
    DisplayMode  m_mode{};
    double       m_sample_rate = 44100.0;
    Spectrum     m_spectrum{};

    // The newest frame is last.
    std::vector<StereoFrame> m_history{};

    // One pixel per level, from the top left. New columns come in on the right.
    std::vector<std::uint32_t> m_image{};

    std::vector<float>                     m_column{};
    double                                 m_frames_to_column{};
    VSTGUI::SharedPointer<VSTGUI::CBitmap> m_bitmap{};

    std::vector<float> m_bars{};
    std::vector<float> m_new_bars{};
};

} // namespace source_dsp
