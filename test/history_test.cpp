#include "engine/engine.hpp"
#include "plugin/history.hpp"

#include <gtest/gtest.h>
#include <pluginterfaces/vst/vsttypes.h>

#include <cstddef>

using namespace source_dsp;

namespace
{

void change(History &history, Steinberg::Vst::ParamID id, double before, double after)
{
    history.begin();
    history.note(id, before);
    history.note(id, after);
    history.end();
}

TEST(HistoryTest, DragIsOneStep)
{
    History history{};
    history.begin();
    for (auto &&value : {0.1, 0.2, 0.3, 0.4})
    {
        history.note(7, value);
    }

    EXPECT_TRUE(history.end());

    auto *step = history.undo();
    ASSERT_NE(step, nullptr);
    ASSERT_EQ(step->parameters.size(), 1);
    EXPECT_EQ(step->parameters[0].id, 7);
    EXPECT_EQ(step->parameters[0].before, 0.1);
    EXPECT_EQ(step->parameters[0].after, 0.4);
    EXPECT_EQ(history.undo(), nullptr);
    EXPECT_EQ(history.redo(), step);
    EXPECT_EQ(history.redo(), nullptr);
}

TEST(HistoryTest, NestedEditsAreOneStep)
{
    PresetValues values{};
    values.is_off[2] = true;

    History history{};
    history.begin();
    change(history, 1, 0.0, 1.0);
    change(history, 2, 0.0, 1.0);
    history.note(5, PresetValues{});
    history.note(5, values);
    EXPECT_FALSE(history.can_undo());
    EXPECT_TRUE(history.end());

    auto *step = history.undo();
    ASSERT_NE(step, nullptr);
    EXPECT_EQ(step->parameters.size(), 2);
    ASSERT_EQ(step->presets.size(), 1);
    EXPECT_EQ(step->presets[0].slot, 5);
    EXPECT_EQ(step->presets[0].before, PresetValues{});
    EXPECT_EQ(step->presets[0].after, values);
    EXPECT_FALSE(history.can_undo());
}

TEST(HistoryTest, SkipsEditsThatChangeNothing)
{
    History history{};
    change(history, 1, 0.5, 0.5);

    // Outside of a step, like while a step is being undone.
    history.note(1, 0.0);
    history.note(1, 1.0);
    EXPECT_FALSE(history.end());
    EXPECT_FALSE(history.can_undo());

    // They don't end up in the next step either.
    change(history, 2, 0.0, 1.0);
    auto *step = history.undo();
    ASSERT_NE(step, nullptr);
    ASSERT_EQ(step->parameters.size(), 1);
    EXPECT_EQ(step->parameters[0].id, 2);
}

TEST(HistoryTest, NewEditReplacesUndoneOnes)
{
    History history{};
    change(history, 1, 0.0, 0.1);
    change(history, 2, 0.0, 0.2);
    history.undo();
    ASSERT_TRUE(history.can_redo());

    change(history, 3, 0.0, 0.3);
    EXPECT_FALSE(history.can_redo());
    for (auto &&id : {3u, 1u})
    {
        auto *step = history.undo();
        ASSERT_NE(step, nullptr);
        ASSERT_EQ(step->parameters.size(), 1);
        EXPECT_EQ(step->parameters[0].id, id);
    }

    EXPECT_FALSE(history.can_undo());
}

TEST(HistoryTest, ForgetsTheOldestSteps)
{
    History history{};
    for (Steinberg::Vst::ParamID i{}; i < MAX_HISTORY_STEPS + 5; ++i)
    {
        change(history, i, 0.0, 1.0);
    }

    std::size_t             count{};
    Steinberg::Vst::ParamID oldest{};
    for (auto *step = history.undo(); step != nullptr; step = history.undo())
    {
        ASSERT_EQ(step->parameters.size(), 1);
        oldest = step->parameters[0].id;
        ++count;
    }

    EXPECT_EQ(count, MAX_HISTORY_STEPS);
    EXPECT_EQ(oldest, 5);
}

// The mouse wheel only ends its edit a moment later, but undo shouldn't have to wait for it.
TEST(HistoryTest, UndoEndsAnOpenEdit)
{
    History history{};
    history.begin();
    history.note(1, 0.0);
    history.note(1, 0.5);

    auto *step = history.undo();
    ASSERT_NE(step, nullptr);
    ASSERT_EQ(step->parameters.size(), 1);
    EXPECT_EQ(step->parameters[0].after, 0.5);
    EXPECT_FALSE(history.end());
    EXPECT_TRUE(history.can_redo());
}

} // namespace
