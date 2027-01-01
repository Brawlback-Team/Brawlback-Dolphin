// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <initializer_list>
#include <numeric>
#include <optional>
#include <span>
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

namespace
{
using ExpansionInterface::CEXIMemoryCard;
using ExpansionInterface::Slot;

// The first free block follows the header, two directories and two allocation tables.
constexpr u32 SAVE_START = Memcard::SYSTEM_AREA_SIZE;
constexpr u32 SECOND_DIRECTORY =
    static_cast<u32>(Memcard::SystemBlock::DirectoryB) * Memcard::BLOCK_SIZE;
constexpr u32 DIRECTORY_TRAILER = SECOND_DIRECTORY + offsetof(Memcard::Directory, m_padding);
constexpr u8 ERASED = 0xff;

class MemoryCardTest : public testing::Test
{
protected:
  static constexpr u8 FIRST_BYTE = 0x12;
  static constexpr u8 NEXT_BYTE = 0x34;
  static constexpr u8 EXTRA_BYTE = 0xab;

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

  // Send the card's wire commands through EXI, including the two-byte sector number.
  static constexpr u8 READ_ARRAY = 0x52;
  static constexpr u8 ERASE_BLOCK = 0xf1;
  static constexpr u8 PAGE_PROGRAM = 0xf2;

  // Single-byte EXI transfers use the high byte of the 32-bit register.
  static constexpr u32 EXI_BYTE_SHIFT = 24;

  void SendByte(u8 byte) { m_card->ImmWrite(static_cast<u32>(byte) << EXI_BYTE_SHIFT, 1); }

  void SendBytes(std::span<const u8> bytes)
  {
    for (u8 byte : bytes)
      SendByte(byte);
  }

  void SendBytes(std::initializer_list<u8> bytes) { SendBytes(std::span{bytes}); }

  void Begin(u8 command, u32 address)
  {
    if (!m_card)
      m_card.emplace(m_system, Slot::A, false, m_header);
    m_card->SetCS(1);
    const u32 sector = address / Memcard::SECTOR_SIZE;
    const u8 sector_high = static_cast<u8>(sector >> CHAR_BIT);
    const u8 sector_low = static_cast<u8>(sector);
    SendBytes({command, sector_high, sector_low});
    if (command != ERASE_BLOCK)
    {
      // The remaining bytes select a page within the sector and a byte within the page.
      const u32 offset = address % Memcard::SECTOR_SIZE;
      const u8 page = static_cast<u8>(offset / Memcard::PROGRAM_BUFFER_SIZE);
      const u8 byte = static_cast<u8>(offset % Memcard::PROGRAM_BUFFER_SIZE);
      SendBytes({page, byte});
    }
  }

  void Program(u32 address, std::span<const u8> bytes)
  {
    Begin(PAGE_PROGRAM, address);
    SendBytes(bytes);
    m_card->SetCS(0);
  }

  void EraseBlock(u32 address)
  {
    Begin(ERASE_BLOCK, address);
    m_card->SetCS(0);
  }

  u8 Read(u32 address)
  {
    Begin(READ_ARRAY, address);
    m_card->ImmRead(4);  // Four dummy bytes precede the requested data.
    const u8 value = static_cast<u8>(m_card->ImmRead(1) >> EXI_BYTE_SHIFT);
    m_card->SetCS(0);
    return value;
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
  Program(next_sector - 1, std::array{FIRST_BYTE, NEXT_BYTE});

  EXPECT_EQ(Read(next_sector - 1), FIRST_BYTE);
  EXPECT_EQ(Read(SAVE_START), NEXT_BYTE);
  EXPECT_EQ(Read(next_sector), ERASED);
}

TEST_F(MemoryCardTest, ProgramBufferWrapsIndependentlyOfDestination)
{
  constexpr u32 next_page = SAVE_START + Memcard::PROGRAM_BUFFER_SIZE;
  std::array<u8, Memcard::PROGRAM_BUFFER_SIZE + 1> bytes;
  std::iota(bytes.begin(), bytes.end(), 0);
  // The extra byte overwrites the first buffered byte before the card commits the write.
  bytes.back() = EXTRA_BYTE;
  Program(SAVE_START, bytes);

  EXPECT_EQ(Read(SAVE_START), EXTRA_BYTE);
  EXPECT_EQ(Read(SAVE_START + 1), 1);
  EXPECT_EQ(Read(next_page - 1), Memcard::PROGRAM_BUFFER_SIZE - 1);
  EXPECT_EQ(Read(next_page), EXTRA_BYTE);
}

TEST_F(MemoryCardTest, EraseLeavesNextBlockIntact)
{
  constexpr u32 next_block = SAVE_START + Memcard::BLOCK_SIZE;
  Program(SAVE_START, std::array{FIRST_BYTE});
  Program(next_block, std::array{NEXT_BYTE});
  EraseBlock(SAVE_START);

  EXPECT_EQ(Read(SAVE_START), ERASED);
  EXPECT_EQ(Read(next_block), NEXT_BYTE);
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
