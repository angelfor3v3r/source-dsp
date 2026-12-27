#include "plugin/change_checker.hpp"
#include "plugin/parameters.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <semaphore>
#include <utility>
#include <vector>

using namespace source_dsp;

// A knob moves much faster than its values can be checked, so the ones in between get skipped, but never the last one. We found that checking every
// value made the DAW lag.
TEST(ChangeCheckerTest, ChecksTheNewestChangeOfEveryPreset)
{
    std::binary_semaphore                      started{0};
    std::binary_semaphore                      can_finish{0};
    std::vector<std::pair<std::size_t, float>> checked{};
    auto                                       make_change = [](std::size_t slot, float value) noexcept
    {
        PresetChange change{.slot = slot};
        change.values.processors[0][0] = value;

        return change;
    };

    ChangeChecker checker{[&](auto &&change)
                          {
                              checked.emplace_back(change.slot, change.values.processors[0][0]);
                              if (checked.size() == 1)
                              {
                                  started.release();
                                  can_finish.acquire();
                              }
                          }};

    checker.add(make_change(1, 1.0f));
    started.acquire();
    EXPECT_FALSE(checker.is_done());

    checker.add(make_change(1, 2.0f));
    checker.add(make_change(2, 3.0f));
    checker.add(make_change(1, 4.0f));
    can_finish.release();
    checker.wait();

    EXPECT_TRUE(checker.is_done());
    EXPECT_EQ(checked, (std::vector<std::pair<std::size_t, float>>{{1, 1.0f}, {1, 4.0f}, {2, 3.0f}}));
}
