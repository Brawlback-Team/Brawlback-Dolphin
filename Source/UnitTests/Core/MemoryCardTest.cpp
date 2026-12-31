// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstddef>
#include <numeric>
#include <optional>
#include <string>

#include <gtest/gtest.h>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/IOFile.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardDirectory.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "DiscIO/Enums.h"
#include "UICommon/UICommon.h"

#include "MemoryCardTestUtils.h"

namespace
{
using namespace MemoryCardTestUtils;
using ExpansionInterface::CEXIMemoryCard;
using ExpansionInterface::Slot;

constexpr u32 SECOND_DIRECTORY =
    static_cast<u32>(Memcard::SystemBlock::DirectoryB) * Memcard::BLOCK_SIZE;
constexpr u32 DIRECTORY_TRAILER = SECOND_DIRECTORY + offsetof(Memcard::Directory, m_padding);

class MemoryCardTest : public testing::Test
{
protected:
  void SetUp() override
  {
    ASSERT_FALSE(m_profile.empty());
    Core::DeclareAsCPUThread();
    UICommon::SetUserDirectory(m_profile);
    Config::Init();
    SConfig::Init();
    // There's no difference between regions in terms of structure, just the encoding.
    // We do need to set a region though, but since we're not testing encoding, we can
    // just set it to unknown.
    SConfig::GetInstance().m_region = DiscIO::Region::Unknown;
    m_header.m_size_mb = Memcard::MBIT_SIZE_MEMORY_CARD_59;
    m_system.GetPowerPC().Init(PowerPC::CPUCore::Interpreter);
    m_system.GetCoreTiming().Init();
    CEXIMemoryCard::Init(m_system.GetCoreTiming());
  }

  void TearDown() override
  {
    if (m_profile.empty())
      return;
    m_card.reset();
    CEXIMemoryCard::Shutdown();
    m_system.GetCoreTiming().Shutdown();
    m_system.GetPowerPC().Shutdown();
    SConfig::Shutdown();
    Config::Shutdown();
    Core::UndeclareAsCPUThread();
    File::DeleteDirRecursively(m_profile);
  }

  CEXIMemoryCard* Card()
  {
    if (!m_card)
      m_card.emplace(m_system, Slot::A, false, m_header);
    return &*m_card;
  }

  void CreateSingleBlockSave()
  {
    Memcard::DEntry entry;
    entry.m_gamecode = {'T', 'E', 'S', 'T'};
    entry.m_block_count = 1;
    File::IOFile file(m_profile + "/test.gci", "wb");
    ASSERT_TRUE(file);
    std::array<u8, Memcard::BLOCK_SIZE> data{};
    ASSERT_TRUE(file.WriteBytes(&entry, sizeof(entry)));
    ASSERT_TRUE(file.WriteBytes(data.data(), data.size()));
  }

  Core::System& m_system = Core::System::GetInstance();
  const std::string m_profile = File::CreateTempDir();
  Memcard::HeaderData m_header{};
  std::optional<CEXIMemoryCard> m_card;
};

TEST_F(MemoryCardTest, ProgramWrapsWithinSector)
{
  constexpr u32 next_sector = SAVE_START + Memcard::SECTOR_SIZE;
  Program(Card(), {FIRST_BYTE, NEXT_BYTE}, next_sector - 1);

  EXPECT_EQ(ReadByte(Card(), next_sector - 1), FIRST_BYTE);
  EXPECT_EQ(ReadByte(Card(), SAVE_START), NEXT_BYTE);
  EXPECT_EQ(ReadByte(Card(), next_sector), ERASED);
}

TEST_F(MemoryCardTest, ProgramBufferWrapsIndependentlyOfDestination)
{
  constexpr u32 next_page = SAVE_START + Memcard::PROGRAM_BUFFER_SIZE;
  std::array<u8, Memcard::PROGRAM_BUFFER_SIZE + 1> bytes;
  std::iota(bytes.begin(), bytes.end(), 0);
  // The extra byte overwrites the first buffered byte before the card commits the write.
  bytes.back() = EXTRA_BYTE;
  Program(Card(), bytes, SAVE_START);

  EXPECT_EQ(ReadByte(Card(), SAVE_START), EXTRA_BYTE);
  EXPECT_EQ(ReadByte(Card(), SAVE_START + 1), 1);
  EXPECT_EQ(ReadByte(Card(), next_page - 1), Memcard::PROGRAM_BUFFER_SIZE - 1);
  EXPECT_EQ(ReadByte(Card(), next_page), EXTRA_BYTE);
}

TEST_F(MemoryCardTest, EraseLeavesNextBlockIntact)
{
  constexpr u32 next_block = SAVE_START + Memcard::BLOCK_SIZE;
  Program(Card(), {FIRST_BYTE}, SAVE_START);
  Program(Card(), {NEXT_BYTE}, next_block);
  EraseBlock(Card());

  EXPECT_EQ(ReadByte(Card(), SAVE_START), ERASED);
  EXPECT_EQ(ReadByte(Card(), next_block), NEXT_BYTE);
}

TEST_F(MemoryCardTest, DirectoryWriteContinuesIntoNextBlock)
{
  GCMemcardDirectory card(m_profile + "/", Slot::A, m_header, 0);
  constexpr u32 address = SECOND_DIRECTORY - 1;
  constexpr std::array<u8, 2> bytes{FIRST_BYTE, NEXT_BYTE};
  ASSERT_EQ(card.Write(address, static_cast<s32>(bytes.size()), bytes.data()), 2);
  std::array<u8, 2> result{};
  ASSERT_EQ(card.Read(address, static_cast<s32>(result.size()), result.data()), 2);
  EXPECT_EQ(result, bytes);
}

TEST_F(MemoryCardTest, ClearBlockErasesEntireSaveBlock)
{
  ASSERT_NO_FATAL_FAILURE(CreateSingleBlockSave());
  GCMemcardDirectory card(m_profile + "/", Slot::A, m_header, 0);
  card.ClearBlock(SAVE_START);

  std::array<u8, Memcard::BLOCK_SIZE> data{};
  constexpr s32 block_size = Memcard::BLOCK_SIZE;
  ASSERT_EQ(card.Read(SAVE_START, block_size, data.data()), block_size);
  EXPECT_TRUE(std::ranges::all_of(data, [](u8 byte) { return byte == ERASED; }));
}

TEST_F(MemoryCardTest, WriteAfterCachedReadPersists)
{
  constexpr u8 changed = 0x42;
  ASSERT_NO_FATAL_FAILURE(CreateSingleBlockSave());
  u8 value = ERASED;
  {
    GCMemcardDirectory card(m_profile + "/", Slot::A, m_header, 0);
    ASSERT_EQ(card.Read(SAVE_START, 1, &value), 1);
    ASSERT_EQ(value, 0);
    ASSERT_EQ(card.Write(SAVE_START, 1, &changed), 1);
  }
  GCMemcardDirectory reopened(m_profile + "/", Slot::A, m_header, 0);
  ASSERT_EQ(reopened.Read(SAVE_START, 1, &value), 1);
  EXPECT_EQ(value, changed);
}

TEST_F(MemoryCardTest, CrossingIntoDirectoryTrailerPublishesDeletion)
{
  ASSERT_NO_FATAL_FAILURE(CreateSingleBlockSave());
  GCMemcardDirectory card(m_profile + "/", Slot::A, m_header, 0);
  u8 value = ERASED;
  ASSERT_EQ(card.Read(SAVE_START, 1, &value), 1);
  ASSERT_EQ(value, 0);

  // The second copy wins ties. Remove its first entry, then touch the trailer
  // with a write starting in the final file entry.
  constexpr auto deleted = Memcard::DEntry::UNINITIALIZED_GAMECODE;
  constexpr s32 gamecode_size = static_cast<s32>(deleted.size());
  ASSERT_EQ(card.Write(SECOND_DIRECTORY, gamecode_size, deleted.data()), gamecode_size);
  const std::array<u8, 2> padding{ERASED, ERASED};
  ASSERT_EQ(card.Write(DIRECTORY_TRAILER - 1, static_cast<s32>(padding.size()), padding.data()), 2);
  EXPECT_EQ(card.Read(SAVE_START, 1, &value), 0);
  EXPECT_EQ(value, ERASED);
}
}  // namespace
