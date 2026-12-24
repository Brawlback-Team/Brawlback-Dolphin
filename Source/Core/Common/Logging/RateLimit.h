// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include <fmt/format.h>

#include "Common/CommonTypes.h"

namespace Common::Log
{
// For a line that can repeat without end, like a send that fails on every packet or a crashed game
// touching every address. The first one is logged, then at most one per period, and that one says
// how many were skipped since the last.
//
//   static Common::Log::RateLimit s_send_failures;
//   if (const auto skipped = s_send_failures.Next())
//     WARN_LOG_FMT(CORE, "failed to send{}", Common::Log::Skipped(*skipped));
class RateLimit
{
public:
  using Clock = std::chrono::steady_clock;

  constexpr explicit RateLimit(Clock::duration period = std::chrono::seconds(5)) : m_period(period)
  {
  }

  // How many were skipped since the last one logged, or nothing if this one should be skipped.
  std::optional<u64> Next() { return Next(Clock::now()); }

  std::optional<u64> Next(Clock::time_point now)
  {
    std::lock_guard lock(m_mutex);
    if (m_logged && now - m_last < m_period)
    {
      ++m_skipped;
      return std::nullopt;
    }
    m_logged = true;
    m_last = now;
    return std::exchange(m_skipped, 0);
  }

private:
  std::mutex m_mutex;
  Clock::duration m_period;
  Clock::time_point m_last{};
  bool m_logged = false;
  u64 m_skipped = 0;
};

// For an error that, once it starts, comes back on every pass of a loop: log when it starts and
// when it stops, not every pass. Not thread-safe; it belongs to the loop.
class ErrorStreak
{
public:
  // Whether this error starts a streak, and so should be logged.
  bool Failed() { return m_count++ == 0; }

  // How many errors the streak that just ended had, or 0 if there wasn't one.
  u64 Succeeded() { return std::exchange(m_count, 0); }

private:
  u64 m_count = 0;
};

// The end of a rate-limited line: nothing if none were skipped.
inline std::string Skipped(u64 skipped)
{
  return skipped == 0 ? std::string{} :
                        fmt::format(" ({} more since the last one logged)", skipped);
}
}  // namespace Common::Log
