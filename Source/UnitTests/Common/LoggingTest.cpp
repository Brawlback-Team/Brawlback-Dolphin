// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>

#include <gtest/gtest.h>

#include "Common/Logging/LogManager.h"
#include "Common/Logging/RateLimit.h"

using namespace std::chrono_literals;

TEST(RateLimit, LogsTheFirstThenOnePerPeriodWithWhatWasSkipped)
{
  Common::Log::RateLimit limit(5s);
  const auto start = Common::Log::RateLimit::Clock::time_point{} + 1h;

  EXPECT_EQ(limit.Next(start), 0u);
  EXPECT_EQ(limit.Next(start + 1s), std::nullopt);
  EXPECT_EQ(limit.Next(start + 4s), std::nullopt);
  EXPECT_EQ(limit.Next(start + 5s), 2u);
  EXPECT_EQ(limit.Next(start + 30s), 0u);
}

TEST(RateLimit, SaysHowManyWereSkipped)
{
  EXPECT_EQ(Common::Log::Skipped(0), "");
  EXPECT_EQ(Common::Log::Skipped(3), " (3 more since the last one logged)");
}

TEST(ErrorStreak, LogsWhereAStreakStartsAndHowLongItWas)
{
  Common::Log::ErrorStreak streak;
  EXPECT_EQ(streak.Succeeded(), 0u);
  EXPECT_TRUE(streak.Failed());
  EXPECT_FALSE(streak.Failed());
  EXPECT_FALSE(streak.Failed());
  EXPECT_EQ(streak.Succeeded(), 3u);
  EXPECT_EQ(streak.Succeeded(), 0u);
  EXPECT_TRUE(streak.Failed());
}

TEST(LogManager, TimestampsHaveTheDateAndAreInUTC)
{
  const auto time = std::chrono::system_clock::time_point{} + 1'797'243'100s + 7ms;
  EXPECT_EQ(Common::Log::LogManager::FormatTimestamp(time), "2026-12-14T10:11:40.007Z");
  // The Qt log window splits lines at this length.
  EXPECT_EQ(Common::Log::LogManager::FormatTimestamp(time).size(), 24u);
}
