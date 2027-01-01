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
