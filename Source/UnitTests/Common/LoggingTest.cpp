// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <string>

#include <gtest/gtest.h>

#include "Common/Logging/HideIpAddresses.h"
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

static std::string Hidden(std::string text)
{
  Common::Log::HideIpAddresses(&text);
  return text;
}

TEST(HideIpAddresses, HidesIPv4)
{
  EXPECT_EQ(Hidden("203.0.113.7"), "[ip]");
  EXPECT_EQ(Hidden("peer 203.0.113.7:51820 and 1.1.1.1."), "peer [ip]:51820 and [ip].");
  EXPECT_EQ(Hidden("addr=192.168.1.20, {\"endpoint\":\"10.0.0.2:9\"}"),
            "addr=[ip], {\"endpoint\":\"[ip]:9\"}");
}

TEST(HideIpAddresses, HidesIPv6)
{
  EXPECT_EQ(Hidden("2001:db8:0:1:2:3:4:5"), "[ip]");
  EXPECT_EQ(Hidden("peer [2001:db8::1]:51820"), "peer [[ip]]:51820");
  EXPECT_EQ(Hidden("node:2001:DB8::1: refused"), "node:[ip]: refused");
  EXPECT_EQ(Hidden("2001:db8::1:51820"), "[ip]:51820");
  EXPECT_EQ(Hidden("2001:db8::1:error"), "[ip]:error");
  EXPECT_EQ(Hidden("fe80::1%eth0 fe80::"), "[ip]%eth0 [ip]");
  EXPECT_EQ(Hidden("::ffff:203.0.113.7:9"), "[ip]:9");
}

TEST(HideIpAddresses, LeavesEverythingElseAlone)
{
  for (const char* text :
       {"", "1.2.3", "1.2.3.4.5", "driver 32.0.101.7085", "300.1.2.3", "2026-12-14T10:11:40.007Z",
        "10:11:40", "00:1a:2b:3c:4d:5e", "std::fill Common::Log", "Rollback.cpp:167",
        "80001234: 38600000"})
  {
    EXPECT_EQ(Hidden(text), text);
  }
}
