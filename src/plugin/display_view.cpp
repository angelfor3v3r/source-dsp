#include "display_view.hpp"

#include "spectrum.hpp"
#include "theme.hpp"

#include <vstgui/lib/cbitmap.h>
#include <vstgui/lib/cdrawcontext.h>
#include <vstgui/lib/cdrawdefs.h>
#include <vstgui/lib/cfont.h>
#include <vstgui/lib/cgraphicspath.h>
#include <vstgui/lib/clinestyle.h>
#include <vstgui/lib/cpoint.h>
#include <vstgui/lib/crect.h>
#include <vstgui/lib/cview.h>
#include <vstgui/lib/platform/iplatformbitmap.h>
#include <vstgui/lib/vstguibase.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace source_dsp
{

namespace
{

constexpr auto COLUMNS_PER_SECOND = 60.0;

// Keeps the spectrogram's labels off of the sound, so they're always readable.
constexpr auto LABEL_WIDTH = 32.0;

// The levels that the colors and the bars cover, in decibels.
constexpr auto QUIETEST_LEVEL = -90.0f;
constexpr auto LOUDEST_LEVEL  = -6.0f;

constexpr auto BAR_WIDTH     = 4.0;
constexpr auto BAR_SPACING   = 6.0;
constexpr auto BAR_FALL_RATE = 45.0; // In decibels per second.

constexpr auto OSCILLOSCOPE_SECONDS = 0.03;
constexpr auto VECTORSCOPE_SECONDS  = 0.03;

struct FrequencyLabel
{
    const char *text{};
    double      frequency{};
};

constexpr auto FREQUENCY_LABELS =
    std::to_array<FrequencyLabel>({{.text = "100", .frequency = 100.0}, {.text = "1k", .frequency = 1000.0}, {.text = "10k", .frequency = 10000.0}});

// From 0 to 1.
auto to_height(float level)
{
    return std::clamp((level - QUIETEST_LEVEL) / (LOUDEST_LEVEL - QUIETEST_LEVEL), 0.0f, 1.0f);
}

// Windows bitmaps store blue first.
auto to_pixel(const Theme &theme, float height) noexcept
{
    auto       &heat = theme.heat;
    std::size_t i    = 1;
    while (i + 1 < heat.size() && height > heat[i].first)
    {
        ++i;
    }

    auto &[low, from] = heat[i - 1];
    auto &[high, to]  = heat[i];
    auto progress     = (height - low) / (high - low);
    auto blend        = [&](std::uint8_t a, std::uint8_t b) noexcept { return (std::uint32_t)std::lerp((float)a, (float)b, progress); };

    return 0xFF000000 | blend(from.red, to.red) << 16 | blend(from.green, to.green) << 8 | blend(from.blue, to.blue);
}

void draw_label(VSTGUI::CDrawContext *context, const Theme &theme, const char *text, const VSTGUI::CRect &rect, VSTGUI::CHoriTxtAlign alignment)
{
    static const auto FONT = VSTGUI::makeOwned<VSTGUI::CFontDesc>("Tahoma", 11);
    context->setFont(FONT);
    context->setFontColor(theme.dim_text);
    context->drawString(text, rect, alignment, false);
}

} // namespace

DisplayView::DisplayView(const Theme &theme) : CView{VSTGUI::CRect{}}, m_theme{theme}, m_history(HISTORY_FRAMES)
{
    CView::setMouseEnabled(false);
}

void DisplayView::set_mode(DisplayMode mode)
{
    m_mode = mode;
    m_image.clear();
    m_bars.clear();
    invalid();
}

void DisplayView::push(std::span<const StereoFrame> frames, double sample_rate)
{
    m_sample_rate = sample_rate;
    m_spectrum.prepare(sample_rate);

    auto seconds = (double)frames.size() / sample_rate;
    while (!frames.empty())
    {
        // Stop at each column, so they stay evenly spaced in time.
        auto count = std::min(frames.size(), (std::size_t)std::ceil(std::max(m_frames_to_column, 1.0)));
        std::ranges::shift_left(m_history, (std::ptrdiff_t)count);
        std::ranges::copy(frames.first(count), m_history.end() - (std::ptrdiff_t)count);
        frames              = frames.subspan(count);
        m_frames_to_column -= (double)count;
        if (m_frames_to_column <= 0.0)
        {
            m_frames_to_column += sample_rate / COLUMNS_PER_SECOND;
            if (m_mode == DisplayMode::Spectrogram)
            {
                add_column();
            }
        }
    }

    if (m_mode == DisplayMode::Spectrum)
    {
        update_bars(seconds);
    }

    invalid();
}

void DisplayView::add_column()
{
    auto width  = (std::size_t)(getWidth() - LABEL_WIDTH);
    auto height = (std::size_t)getHeight();
    if (m_image.size() != width * height)
    {
        m_image.assign(width * height, to_pixel(m_theme, 0.0f));
        m_column.assign(height, 0.0f);
    }

    m_spectrum.analyze(std::span{m_history}.last(m_spectrum.frame_count()), m_column);

    // Moving the whole image also puts the first pixel of each row at the end of the row above. The new column covers those.
    std::ranges::shift_left(m_image, 1);
    for (std::size_t i{}; i < height; ++i)
    {
        m_image[(i + 1) * width - 1] = to_pixel(m_theme, to_height(m_column[height - 1 - i]));
    }
}

void DisplayView::update_bars(double seconds)
{
    auto count = (std::size_t)((getWidth() + BAR_SPACING - BAR_WIDTH) / BAR_SPACING);
    if (m_bars.size() != count)
    {
        m_bars.assign(count, QUIETEST_LEVEL);
        m_new_bars.assign(count, QUIETEST_LEVEL);
    }

    m_spectrum.analyze(std::span{m_history}.last(m_spectrum.frame_count()), m_new_bars);

    for (std::size_t i{}; i < count; ++i)
    {
        m_bars[i] = std::max(m_new_bars[i], m_bars[i] - (float)(BAR_FALL_RATE * seconds));
    }
}

void DisplayView::draw(VSTGUI::CDrawContext *context)
{
    context->setDrawMode(VSTGUI::kAliasing);
    context->setLineStyle(VSTGUI::kLineSolid);
    context->setLineWidth(1.0);
    context->setFillColor(m_theme.heat.front().second);
    context->drawRect(getViewSize(), VSTGUI::kDrawFilled);

    switch (m_mode)
    {
    case DisplayMode::Spectrogram:
    {
        draw_spectrogram(context);

        break;
    }

    case DisplayMode::Spectrum:
    {
        draw_spectrum(context);

        break;
    }

    case DisplayMode::Oscilloscope:
    {
        draw_oscilloscope(context);

        break;
    }

    case DisplayMode::Vectorscope:
    {
        draw_vectorscope(context);

        break;
    }

    case DisplayMode::Off: break;
    }

    setDirty(false);
}

void DisplayView::update_bitmap(std::size_t width, std::size_t height)
{
    if (m_bitmap == nullptr)
    {
        m_bitmap = VSTGUI::makeOwned<VSTGUI::CBitmap>((double)width, (double)height);
    }

    auto pixels = m_bitmap->getPlatformBitmap()->lockPixels(true);
    if (pixels == nullptr)
    {
        return;
    }

    for (std::size_t i{}; i < height; ++i)
    {
        std::copy_n(m_image.begin() + (std::ptrdiff_t)(i * width), width, (std::uint32_t *)(pixels->getAddress() + i * pixels->getBytesPerRow()));
    }
}

void DisplayView::draw_spectrogram(VSTGUI::CDrawContext *context)
{
    auto &view = getViewSize();
    if (!m_image.empty())
    {
        auto width  = (std::size_t)(getWidth() - LABEL_WIDTH);
        auto height = m_image.size() / width;
        update_bitmap(width, height);
        context->drawBitmap(m_bitmap, {view.left + LABEL_WIDTH, view.top, view.right, view.bottom});
    }

    for (auto &&[text, frequency] : FREQUENCY_LABELS)
    {
        auto y = std::round(view.bottom - Spectrum::position_of(frequency) * view.getHeight());
        context->setFillColor(m_theme.dim_text);
        context->drawRect({view.left + LABEL_WIDTH - 5.0, y, view.left + LABEL_WIDTH - 1.0, y + 1.0}, VSTGUI::kDrawFilled);
        draw_label(context, m_theme, text, {view.left, y - 7.0, view.left + LABEL_WIDTH - 8.0, y + 7.0}, VSTGUI::kRightText);
    }
}

void DisplayView::draw_spectrum(VSTGUI::CDrawContext *context)
{
    auto &view = getViewSize();
    for (auto &&[text, frequency] : FREQUENCY_LABELS)
    {
        auto x = std::round(view.left + Spectrum::position_of(frequency) * view.getWidth());
        context->setFillColor(m_theme.window_background);
        context->drawRect({x, view.top, x + 1.0, view.bottom}, VSTGUI::kDrawFilled);
        draw_label(context, m_theme, text, {x + 4.0, view.top + 1.0, x + 40.0, view.top + 15.0}, VSTGUI::kLeftText);
    }

    context->setFillColor(m_theme.accent);
    for (std::size_t i{}; i < m_bars.size(); ++i)
    {
        auto x      = view.left + (double)i * BAR_SPACING;
        auto height = std::round((double)to_height(m_bars[i]) * view.getHeight());
        if (height > 0.0)
        {
            context->drawRect({x, view.bottom - height, x + BAR_WIDTH, view.bottom}, VSTGUI::kDrawFilled);
        }
    }
}

void DisplayView::draw_oscilloscope(VSTGUI::CDrawContext *context)
{
    auto &view   = getViewSize();
    auto  middle = std::round(view.top + view.getHeight() / 2.0);
    context->setFillColor(m_theme.window_background);
    context->drawRect({view.left, middle, view.right, middle + 1.0}, VSTGUI::kDrawFilled);

    auto mono  = [&](std::size_t i) noexcept { return (m_history[i].left + m_history[i].right) * 0.5f; };
    auto count = (std::size_t)(m_sample_rate * OSCILLOSCOPE_SECONDS);

    // Start where the wave crosses zero on its way up, so a steady note stands still.
    auto newest_start = m_history.size() - count;
    auto start        = newest_start;
    while (start > newest_start - count && (mono(start - 1) >= 0.0f || mono(start) < 0.0f))
    {
        --start;
    }

    if (start == newest_start - count)
    {
        start = newest_start;
    }

    context->setFillColor(m_theme.accent);
    auto width = (std::size_t)view.getWidth();
    auto to_y  = [&](float sample) { return std::round(middle - (double)std::clamp(sample, -1.0f, 1.0f) * (view.getHeight() / 2.0 - 2.0)); };
    for (std::size_t i{}; i < width; ++i)
    {
        // Each column goes from the lowest to the highest sample in it, and includes the next one so there are no gaps.
        auto first             = start + i * (count - 1) / width;
        auto last              = start + (i + 1) * (count - 1) / width;
        auto [lowest, highest] = std::pair{mono(first), mono(first)};
        for (auto j = first; j <= last; ++j)
        {
            lowest  = std::min(lowest, mono(j));
            highest = std::max(highest, mono(j));
        }

        auto x = view.left + (double)i;
        context->drawRect({x, to_y(highest), x + 1.0, to_y(lowest) + 1.0}, VSTGUI::kDrawFilled);
    }
}

// Mono is a vertical line, and a sound on only one side leans that way.
void DisplayView::draw_vectorscope(VSTGUI::CDrawContext *context)
{
    auto &view   = getViewSize();
    auto  center = view.getCenter();
    auto  radius = view.getHeight() / 2.0 - 2.0;
    context->setDrawMode(VSTGUI::kAntiAliasing);
    context->setFrameColor(m_theme.window_background);
    context->drawLine({center.x - radius, center.y - radius}, {center.x + radius, center.y + radius});
    context->drawLine({center.x - radius, center.y + radius}, {center.x + radius, center.y - radius});
    context->drawLine({center.x, center.y - radius}, {center.x, center.y + radius});
    draw_label(context, m_theme, "L", {center.x - radius - 16.0, view.top, center.x - radius - 4.0, view.top + 14.0}, VSTGUI::kRightText);
    draw_label(context, m_theme, "R", {center.x + radius + 4.0, view.top, center.x + radius + 16.0, view.top + 14.0}, VSTGUI::kLeftText);

    auto path = VSTGUI::owned(context->createGraphicsPath());
    if (path == nullptr)
    {
        return;
    }

    auto frames = std::span{m_history}.last((std::size_t)(m_sample_rate * VECTORSCOPE_SECONDS));
    for (std::size_t i{}; i < frames.size(); ++i)
    {
        auto           left  = (double)std::clamp(frames[i].left, -1.0f, 1.0f);
        auto           right = (double)std::clamp(frames[i].right, -1.0f, 1.0f);
        VSTGUI::CPoint point{center.x + (right - left) * 0.5 * radius, center.y - (left + right) * 0.5 * radius};
        if (i == 0)
        {
            path->beginSubpath(point);
        }
        else
        {
            path->addLine(point);
        }
    }

    context->setFrameColor(m_theme.accent);
    context->drawGraphicsPath(path, VSTGUI::CDrawContext::kPathStroked);
}

} // namespace source_dsp
