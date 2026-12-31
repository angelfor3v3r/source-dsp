#pragma once

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <system_error>
#include <Windows.h>

// Gives each test an empty folder of its own, and deletes it afterwards.
class DirectoryTest : public testing::Test
{
protected:
    void SetUp() override
    {
        // Every test runs in its own process, and they can run at the same time, even the same one from two builds.
        auto *test  = testing::UnitTest::GetInstance()->current_test_info();
        auto  root  = std::filesystem::temp_directory_path() / "source-dsp-tests" / std::to_string(GetCurrentProcessId());
        m_directory = root / test->test_suite_name() / test->name();

        // An older process with the same number may have crashed and left its files.
        std::filesystem::remove_all(m_directory);
        std::filesystem::create_directories(m_directory);
    }

    void TearDown() override
    {
        std::error_code error{};
        std::filesystem::remove_all(m_directory.parent_path().parent_path(), error);
    }

    std::filesystem::path m_directory{};
};
