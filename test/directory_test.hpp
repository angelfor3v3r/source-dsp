#pragma once

#include <gtest/gtest.h>

#include <filesystem>
#include <system_error>

// Gives each test an empty folder of its own, and deletes it afterwards.
class DirectoryTest : public testing::Test
{
protected:
    void SetUp() override
    {
        // Every test runs in its own process, and they can run at the same time.
        auto *test  = testing::UnitTest::GetInstance()->current_test_info();
        m_directory = std::filesystem::temp_directory_path() / "source-dsp-tests" / test->test_suite_name() / test->name();
        std::filesystem::create_directories(m_directory);
    }

    void TearDown() override
    {
        std::error_code error{};
        std::filesystem::remove_all(m_directory, error);
    }

    std::filesystem::path m_directory{};
};
