#include "directory_test.hpp"
#include "effect/catalog.hpp"
#include "effect/presets.hpp"
#include "engine/engine.hpp"
#include "helpers.hpp"
#include "plugin/parameters.hpp"
#include "plugin/user_presets.hpp"
#include "utility.hpp"

#include <gtest/gtest.h>
#include <pluginterfaces/base/ftypes.h>
#include <pluginterfaces/base/smartpointer.h>
#include <public.sdk/source/common/memorystream.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <string>

using namespace source_dsp;
using namespace Steinberg;

namespace
{

class UserPresetsTest : public DirectoryTest
{};

auto make_preset() noexcept
{
    SavedPreset preset{.identity = {.game = PresetGame::Deadlock, .name = "Radio Voice", .fingerprint = 0x123456789ABCDEF0}};
    preset.values.processors[1][2] = 0.5f;
    preset.values.processors[3][0] = 20.0f;
    preset.values.is_off[1]        = true;
    preset.values.added[3]         = ProcessorType::MixDelay;
    preset.values.order            = {3, 1, 2, 0, 4, 5};

    return preset;
}

TEST_F(UserPresetsTest, KeepsEverythingInTheFile)
{
    auto preset = make_preset();
    auto path   = m_directory / u"Räume 音.sdpreset";
    ASSERT_TRUE(save_user_preset(path, preset));

    auto contents = read_file(path).value();
    auto stream   = owned(new MemoryStream{contents.data(), (TSize)contents.size()});
    EXPECT_EQ(read_preset(stream), preset);

    // Sending one to someone can cut it off anywhere.
    for (std::size_t size{}; size < contents.size(); ++size)
    {
        auto cut = owned(new MemoryStream{contents.data(), (TSize)size});
        EXPECT_FALSE(read_preset(cut)) << size;
    }
}

TEST_F(UserPresetsTest, SaysWhyItCannotSave)
{
    auto result = save_user_preset(m_directory / "missing" / "Preset.sdpreset", make_preset());
    ASSERT_FALSE(result);
    EXPECT_TRUE(result.error().starts_with("Couldn't write `Preset.sdpreset`: ")) << result.error();
}

TEST_F(UserPresetsTest, OnlyListsPresetsThatCanPlay)
{
    auto missing = find_missing_base();
    if (!missing.empty())
    {
        GTEST_SKIP() << missing;
    }

    auto catalog = Catalog::shared();
    ASSERT_EQ(catalog->error(), "");

    std::size_t slot = 1;
    while (slot < PRESET_SLOT_COUNT
           && ((*catalog)[slot].identity.game != PresetGame::Source || (*catalog)[slot].effects.types[0] != ProcessorType::Delay))
    {
        ++slot;
    }

    ASSERT_LT(slot, PRESET_SLOT_COUNT);
    auto       &base = (*catalog)[slot];
    SavedPreset preset{.identity = base.identity, .values = base.effects.values};

    // Without a change, it isn't a preset of its own.
    ASSERT_TRUE(save_user_preset(m_directory / "Unchanged.sdpreset", preset));

    preset.values.is_off[0] = true;
    ASSERT_TRUE(save_user_preset(m_directory / u"Räume 音.sdpreset", preset));

    // The other game doesn't have to be there, since this one has the same preset.
    auto other_game          = preset;
    other_game.identity.game = PresetGame::Deadlock;
    ASSERT_TRUE(save_user_preset(m_directory / "LOUD.SDPRESET", other_game));
    ASSERT_TRUE(save_user_preset(m_directory / "Not a preset.txt", preset));
    ASSERT_TRUE(write_file(m_directory / "Damaged.sdpreset", "This isn't one."));

    auto unknown                 = preset;
    unknown.identity.fingerprint = 1;
    ASSERT_TRUE(save_user_preset(m_directory / "Missing game.sdpreset", unknown));

    // Values that no slider allows get cleaned, like the ones from a project.
    auto broken = preset;
    broken.values.processors[0].fill(std::numeric_limits<float>::quiet_NaN());
    ASSERT_TRUE(save_user_preset(m_directory / "Broken values.sdpreset", broken));

    auto pack = std::filesystem::path{u"Päck"} / "Rooms";
    std::filesystem::create_directories(m_directory / pack);
    ASSERT_TRUE(save_user_preset(m_directory / pack / "In a pack.sdpreset", preset));

    auto found = read_user_presets(m_directory, *catalog);
    std::ranges::sort(found, {}, &UserPreset::name);
    ASSERT_EQ(found.size(), 4);
    EXPECT_EQ(found[0].name, "Broken values");
    EXPECT_EQ(found[0].path, "Broken values.sdpreset");
    EXPECT_EQ(found[1].name, "In a pack");
    EXPECT_EQ(found[1].path, pack / "In a pack.sdpreset");
    EXPECT_EQ(found[2].name, "LOUD");
    EXPECT_EQ(found[3].name, "Räume 音");
    for (auto &&user : found)
    {
        EXPECT_EQ(user.slot, slot);
        EXPECT_EQ(user.values, preset.values);
    }

    EXPECT_TRUE(read_user_presets(m_directory / "missing", *catalog).empty());
}

} // namespace
