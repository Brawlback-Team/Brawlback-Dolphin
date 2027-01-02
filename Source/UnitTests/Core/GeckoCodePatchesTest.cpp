// Copyright 2027 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <initializer_list>
#include <optional>
#include <utility>
#include <vector>

#include "Common/CommonTypes.h"
#include "Core/GeckoCode.h"

namespace
{
using Writes = std::vector<Gecko::CodePatches::Write>;

constexpr u32 LIST_ADDRESS = 0x80002340;

std::optional<Gecko::CodePatches> GetPatches(std::initializer_list<std::pair<u32, u32>> lines)
{
  Gecko::GeckoCode code;
  for (const auto& [address, data] : lines)
    code.codes.push_back({address, data, {}});
  return Gecko::GetCodePatches(code, LIST_ADDRESS);
}
}  // namespace

TEST(GeckoCodePatches, WritesAndFills)
{
  const auto patches = GetPatches({{0xe0000000, 0x80008000},
                                   {0x046847c0, 0x60000000},
                                   {0x05000000, 0x12345678},
                                   {0x00001000, 0x000100ab},
                                   {0x02002000, 0x0001cdef}});
  ASSERT_TRUE(patches);
  EXPECT_TRUE(patches->hook_code.empty());
  EXPECT_EQ(patches->writes, (Writes{{0x806847c0, 0x60000000, 4},
                                     {0x81000000, 0x12345678, 4},
                                     {0x80001000, 0xab, 1},
                                     {0x80001001, 0xab, 1},
                                     {0x80002000, 0xcdef, 2},
                                     {0x80002002, 0xcdef, 2}}));
}

// The real code handler only rounds the address down for four byte writes.
TEST(GeckoCodePatches, OnlyFourByteWritesAreAligned)
{
  const auto patches = GetPatches({{0x02002001, 0x0001cdef}, {0x04003003, 0x60000000}});
  ASSERT_TRUE(patches);
  EXPECT_EQ(patches->writes, (Writes{{0x80002001, 0xcdef, 2},
                                     {0x80002003, 0xcdef, 2},
                                     {0x80003000, 0x60000000, 4}}));
}

TEST(GeckoCodePatches, StringSkipsItsOwnLines)
{
  const auto patches =
      GetPatches({{0x06001000, 5}, {0x01020304, 0x05000000}, {0x04002000, 0x60000000}});
  ASSERT_TRUE(patches);
  EXPECT_EQ(patches->writes, (Writes{{0x80001000, 1, 1},
                                     {0x80001001, 2, 1},
                                     {0x80001002, 3, 1},
                                     {0x80001003, 4, 1},
                                     {0x80001004, 5, 1},
                                     {0x80002000, 0x60000000, 4}}));
}

// These are the branches the real code handler wrote for this hook.
TEST(GeckoCodePatches, HookJumpsToTheListAndBack)
{
  const auto patches = GetPatches({{0xc20f15e0, 2},
                                   {0x11111111, 0x22222222},
                                   {0x33333333, 0x00000000},
                                   {0x04002000, 0x60000000}});
  ASSERT_TRUE(patches);
  EXPECT_EQ(patches->hook_code, (Writes{{0x80002348, 0x11111111, 4},
                                        {0x8000234c, 0x22222222, 4},
                                        {0x80002350, 0x33333333, 4}}));
  EXPECT_EQ(patches->writes, (Writes{{0x80002354, 0x480ef290, 4},
                                     {0x800f15e0, 0x4bf10d68, 4},
                                     {0x80002000, 0x60000000, 4}}));
}

TEST(GeckoCodePatches, RefusesWhatItCannotApply)
{
  EXPECT_FALSE(GetPatches({{0x20001000, 0x00000001}, {0x04002000, 0x60000000}}));
  EXPECT_FALSE(GetPatches({{0x42000000, 0x90000000}}));
  EXPECT_FALSE(GetPatches({{0x14001000, 0x60000000}}));
  EXPECT_FALSE(GetPatches({{0xe0000000, 0x90008000}}));
  // These say they have more lines than they do.
  EXPECT_FALSE(GetPatches({{0xc20f15e0, 2}, {0x60000000, 0x00000000}}));
  EXPECT_FALSE(GetPatches({{0x06001000, 9}, {0x01020304, 0x05060708}}));
  EXPECT_FALSE(GetPatches({{0xc20f15e0, 0}}));
}

// The guest has to skip the same codes as the host, so one bad code can't take the rest with it.
TEST(GeckoCodePatches, SyncedLinesAreSplitLikeOurOwnCodes)
{
  std::vector<Gecko::GeckoCode> own_codes(2);
  own_codes[0].name = "Supported";
  own_codes[0].codes.push_back({0x046f5d58, 0x930f0008, {}});
  own_codes[1].name = "Unsupported";
  own_codes[1].codes.push_back({0x42000000, 0x80000000, {}});
  const std::vector<std::pair<u32, u32>> lines = {{0x046f5d58, 0x930f0008},
                                                  {0x42000000, 0x80000000}};

  const auto codes = Gecko::GroupSyncedLines(lines, own_codes);
  ASSERT_EQ(codes.size(), 2u);
  EXPECT_EQ(codes, own_codes);
  EXPECT_TRUE(codes[0].enabled && codes[1].enabled);
  EXPECT_TRUE(Gecko::GetCodePatches(codes[0], LIST_ADDRESS));
  EXPECT_FALSE(Gecko::GetCodePatches(codes[1], LIST_ADDRESS + 8));
}

TEST(GeckoCodePatches, SyncedLinesStayTogetherWithoutMatchingCodes)
{
  const std::vector<std::pair<u32, u32>> lines = {{0x04001000, 1}, {0x04002000, 2}};
  const auto codes = Gecko::GroupSyncedLines(lines, {});
  ASSERT_EQ(codes.size(), 1u);
  EXPECT_TRUE(codes[0].enabled);
  ASSERT_EQ(codes[0].codes.size(), 2u);
  EXPECT_EQ(codes[0].codes[1].address, 0x04002000u);
  EXPECT_EQ(codes[0].codes[1].data, 2u);

  EXPECT_TRUE(Gecko::GroupSyncedLines({}, {}).empty());
}
