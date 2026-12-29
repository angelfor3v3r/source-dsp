#include "plugin/spectrum.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

using namespace source_dsp;

// Half scale is -6 dB, no matter the note, the sample rate or which side it's on.
TEST(SpectrumTest, ShowsNotesInTheRightPlace)
{
    Spectrum spectrum{};
    for (auto &&sample_rate : {32000.0, 44100.0, 48000.0, 96000.0, 192000.0, 384000.0})
    {
        spectrum.prepare(sample_rate);
        for (auto &&frequency : {60.0, 440.0, 1000.0, 9000.0})
        {
            // Low notes are on the left and high ones on the right.
            auto side = frequency < 500.0 ? &StereoFrame::left : &StereoFrame::right;

            std::vector<StereoFrame> frames(spectrum.frame_count());
            for (std::size_t i{}; i < frames.size(); ++i)
            {
                frames[i].*side = 0.5f * (float)std::sin(2.0 * std::numbers::pi * frequency * (double)i / sample_rate);
            }

            constexpr std::size_t BAR_COUNT = 110;
            std::vector<float>    levels(BAR_COUNT);
            spectrum.analyze(frames, levels);

            auto loudest = std::ranges::max_element(levels);
            EXPECT_NEAR((double)(loudest - levels.begin()) + 0.5, Spectrum::position_of(frequency) * (double)BAR_COUNT, 1.6)
                << sample_rate
                << " "
                << frequency;

            // A note between two of the analysis's steps comes out up to 1.4 dB quieter.
            EXPECT_NEAR(*loudest, -6.0f, 1.6f) << sample_rate << " " << frequency;

            // Two octaves away there's nothing left of it.
            auto far = (std::size_t)(Spectrum::position_of(frequency * (frequency < 5000.0 ? 4.0 : 0.25)) * (double)BAR_COUNT);
            ASSERT_LT(far, levels.size());
            EXPECT_LT(levels[far], -60.0f) << sample_rate << " " << frequency;
        }
    }
}

// The display only keeps this much sound.
TEST(SpectrumTest, NeverNeedsMoreThanItSays)
{
    Spectrum spectrum{};
    for (auto &&sample_rate : {8000.0, 192000.0, 352800.0, 384000.0, 768000.0, 1536000.0})
    {
        spectrum.prepare(sample_rate);
        EXPECT_LE(spectrum.frame_count(), Spectrum::MAX_FRAMES) << sample_rate;
    }
}
