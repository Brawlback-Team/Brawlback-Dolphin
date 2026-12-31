// Copyright 2026 YouGame
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstddef>
#include <string>
#include <utility>

#include <gtest/gtest.h>

// Match the Windows LoadImage macro used when compiling SnapshotRing.
#ifdef _WIN32
#include <Windows.h>
#endif

#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/IOFile.h"
#include "Common/ScopeGuard.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Channel.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardDirectory.h"
#include "Core/HW/Memmap.h"
#include "Core/Rollback/GekkoRollback.h"
#include "Core/Rollback/Rollback.h"
#include "Core/Rollback/StorageRollback.h"
#include "Core/System.h"

#include "../MemoryCardTestUtils.h"
#include "StorageRollbackTestBase.h"

namespace
{
using namespace MemoryCardTestUtils;
using ExpansionInterface::Slot;
using Rollback::StorageId;

constexpr u16 SAVE_BLOCK_COUNT = 8;
constexpr u32 FIRST_DIRECTORY =
    static_cast<u32>(Memcard::SystemBlock::DirectoryA) * Memcard::BLOCK_SIZE;
constexpr u32 SECOND_SAVE_BLOCK = SAVE_START + Memcard::BLOCK_SIZE;
constexpr u32 SECOND_SAVE_SECTOR = SAVE_START + Memcard::SECTOR_SIZE;
constexpr u32 DMA_BUFFER = 0x1000;  // Scratch space in emulated RAM.
constexpr u8 ORIGINAL_GCI_BYTE = 0x7a;

class StorageRollbackMemoryCardTest : public StorageRollbackTestBase
{
protected:
  void ConfigureDevices() override
  {
    // Use the smallest card (59 free blocks) for both slots.
    Config::SetCurrent(Config::MAIN_MEMORY_CARD_SIZE, 0);
    Config::SetCurrent(Config::MAIN_SLOT_A, ExpansionInterface::EXIDeviceType::MemoryCard);
    Config::SetCurrent(Config::MAIN_SLOT_B, ExpansionInterface::EXIDeviceType::MemoryCard);
    Config::SetCurrent(Config::MAIN_MEMCARD_A_PATH, ProfilePath() + "/card-a.raw");
    Config::SetCurrent(Config::MAIN_MEMCARD_A_PATH_OVERRIDE, ProfilePath() + "/card-a.raw");
    Config::SetCurrent(Config::MAIN_MEMCARD_B_PATH, ProfilePath() + "/card-b.raw");
  }

  IEXIDevice* Card(Slot slot) { return m_system.GetExpansionInterface().GetDevice(slot); }

  void CheckCardRemoval()
  {
    using namespace ExpansionInterface;
    auto* channel = m_system.GetExpansionInterface().GetChannel(SlotToEXIChannel(Slot::A));
    const int index = SlotToEXIDevice(Slot::A);
    auto* card = Card(Slot::A);
    const auto type = card->m_device_type;
    ASSERT_TRUE(Save(0));
    Program(card, {FIRST_BYTE});
    ASSERT_TRUE(Save(1));
    ASSERT_TRUE(Save(2));  // No retained snapshot can undo FIRST_BYTE.
    Program(card, {NEXT_BYTE});

    EXPECT_EQ(ReadByte(card), NEXT_BYTE);

    // Force teardown without resetting the ring first, then reopen the backing store.
    channel->AddDevice(EXIDeviceType::None, index);
    channel->AddDevice(type, index);
    EXPECT_EQ(ReadByte(Card(Slot::A)), FIRST_BYTE);
  }
};

TEST_F(StorageRollbackMemoryCardTest, PreservesRetiredWritesOnRemoval)
{
  CheckCardRemoval();
}

TEST_F(StorageRollbackMemoryCardTest, LocksEXIDevicesDuringMatch)
{
  using namespace ExpansionInterface;
  auto& exi = m_system.GetExpansionInterface();
  auto& timing = m_system.GetCoreTiming();
  exi.GetChannel(SlotToEXIChannel(Slot::B))
      ->AddDevice(EXIDeviceType::None, SlotToEXIDevice(Slot::B));

  // Start a local session without a network peer or any saved snapshots.
  Rollback::GekkoSessionOptions options;
  options.stress_test = true;
  options.native_stress = true;
  ASSERT_TRUE(Rollback::StartGekkoSession("Card test", 1, 1, 1, {}, 0, 3, options));
  Common::ScopeGuard stop_session([] { Rollback::StopGekkoSession(); });

  const auto before = timing.GetScheduledEventsSummary();
  exi.ChangeDevice(Slot::A, EXIDeviceType::None, CoreTiming::FromThread::CPU);
  exi.ChangeDevice(Slot::A, EXIDeviceType::MemoryCardFolder, CoreTiming::FromThread::CPU);
  exi.ChangeDevice(Slot::B, EXIDeviceType::MemoryCard, CoreTiming::FromThread::CPU);
  exi.ChangeDevice(Slot::SP1, EXIDeviceType::None, CoreTiming::FromThread::CPU);
  EXPECT_EQ(timing.GetScheduledEventsSummary(), before);

  Program(Card(Slot::A), {FIRST_BYTE});
  EXPECT_EQ(ReadByte(Card(Slot::A)), FIRST_BYTE);
  EraseBlock(Card(Slot::A));
  EXPECT_EQ(ReadByte(Card(Slot::A)), ERASED);

  stop_session.Exit();
  const auto after = timing.GetScheduledEventsSummary();
  exi.ChangeDevice(Slot::B, EXIDeviceType::MemoryCard, CoreTiming::FromThread::CPU);
  EXPECT_NE(timing.GetScheduledEventsSummary(), after);
}

TEST_F(StorageRollbackMemoryCardTest, InitialCommandStateHasZeroAddress)
{
  auto* card = Card(Slot::A);
  Rollback::SnapshotScope scope;
  const auto capture = [card] {
    std::array<u8, 256> bytes{};
    u8* ptr = bytes.data();
    PointerWrap state(&ptr, bytes.size(), PointerWrap::Mode::Write);
    card->DoState(state);
    EXPECT_TRUE(state.IsWriteMode());
    return bytes;
  };
  const auto initial = capture();
  Begin(card, PAGE_PROGRAM, 0);
  card->SetCS(1);
  SendByte(card, 0);  // Restore the initial NintendoID command and position.
  card->SetCS(1);
  EXPECT_EQ(capture(), initial);
}

TEST_F(StorageRollbackMemoryCardTest, RewindsBothCardsAndReplaysWrites)
{
  auto* a = Card(Slot::A);
  auto* b = Card(Slot::B);
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  const u8 original_a = ReadByte(a);
  const u8 original_b = ReadByte(b);
  const auto first = Save(0);
  ASSERT_TRUE(first);
  ASSERT_TRUE((*first)[StorageId::GCNMemCardA]);
  ASSERT_TRUE((*first)[StorageId::GCNMemCardB]);
  Program(a, {FIRST_BYTE});
  Program(a, {NEXT_BYTE}, SAVE_START + 1);
  Program(b, {EXTRA_BYTE});
  const auto second = Save(1);
  ASSERT_TRUE(second);
  EXPECT_EQ(*(*second)[StorageId::GCNMemCardA] - *(*first)[StorageId::GCNMemCardA], 1u);
  EXPECT_EQ(*(*second)[StorageId::GCNMemCardB] - *(*first)[StorageId::GCNMemCardB], 1u);
  EXPECT_EQ(ReadByte(a), FIRST_BYTE);
  EXPECT_EQ(ReadByte(a, SAVE_START + 1), NEXT_BYTE);
  EXPECT_EQ(ReadByte(b), EXTRA_BYTE);

  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(a), original_a);
  EXPECT_EQ(ReadByte(b), original_b);
  Program(a, {FIRST_BYTE});
  Program(a, {NEXT_BYTE}, SAVE_START + 1);
  Program(b, {EXTRA_BYTE});
  EXPECT_EQ(Save(1), second);
}

TEST_F(StorageRollbackMemoryCardTest, RestoresCommandInProgress)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(card);
  Begin(card, PAGE_PROGRAM, SAVE_START);
  SendByte(card, FIRST_BYTE);
  // Snapshot the partially filled programming buffer, then replace the second byte on replay.
  ASSERT_TRUE(Save(0));
  SendByte(card, NEXT_BYTE);
  card->SetCS(0);
  ASSERT_TRUE(Load(0));
  SendByte(card, EXTRA_BYTE);
  card->SetCS(0);
  EXPECT_EQ(ReadByte(card), FIRST_BYTE);
  EXPECT_EQ(ReadByte(card, SAVE_START + 1), EXTRA_BYTE);
}

TEST_F(StorageRollbackMemoryCardTest, RestoresErasedBlock)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(card);
  Program(card, {0x42});
  ASSERT_TRUE(Save(0));
  EraseBlock(card);
  EXPECT_EQ(ReadByte(card), ERASED);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card), 0x42);
}

TEST_F(StorageRollbackMemoryCardTest, RewindsChipEraseIncludingLastBlock)
{
  constexpr u8 chip_erase = 0xf4;
  constexpr u32 last_byte = Memcard::MBIT_SIZE_MEMORY_CARD_59 * Memcard::BYTES_PER_MBIT - 1;
  auto* card = Card(Slot::A);
  Program(card, {FIRST_BYTE});
  Program(card, {NEXT_BYTE}, last_byte);
  ASSERT_TRUE(Save(0));

  card->SetCS(1);
  SendBytes(card, {chip_erase, 0, 0});
  card->SetCS(0);
  EXPECT_EQ(ReadByte(card), ERASED);
  EXPECT_EQ(ReadByte(card, last_byte), ERASED);

  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card), FIRST_BYTE);
  EXPECT_EQ(ReadByte(card, last_byte), NEXT_BYTE);
}

TEST_F(StorageRollbackMemoryCardTest, RewindsWriteAcrossBlockBoundary)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(card);
  // Start one byte before the boundary so a two-byte DMA touches both blocks.
  constexpr u32 address = SECOND_SAVE_BLOCK - 1;
  const u8 before_first = ReadByte(card, address);
  const u8 before_second = ReadByte(card, SECOND_SAVE_BLOCK);
  const auto first = Save(0);
  ASSERT_TRUE(first);
  Begin(card, PAGE_PROGRAM, address);
  u8* data = m_system.GetMemory().GetPointerForRange(DMA_BUFFER, 2);
  ASSERT_TRUE(data);
  data[0] = FIRST_BYTE;
  data[1] = NEXT_BYTE;
  card->DMAWrite(DMA_BUFFER, 2);
  const auto second = Save(1);
  ASSERT_TRUE(second);
  ASSERT_TRUE((*first)[StorageId::GCNMemCardA]);
  ASSERT_TRUE((*second)[StorageId::GCNMemCardA]);
  EXPECT_EQ(*(*second)[StorageId::GCNMemCardA] - *(*first)[StorageId::GCNMemCardA], 2u);
  EXPECT_EQ(ReadByte(card, address), FIRST_BYTE);
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_BLOCK), NEXT_BYTE);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card, address), before_first);
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_BLOCK), before_second);
}

TEST_F(StorageRollbackMemoryCardTest, RewindsOldestRetainedCardSnapshot)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(card);
  ASSERT_TRUE(Save(0));
  Program(card, {FIRST_BYTE});
  const auto first = Save(1);
  ASSERT_TRUE(first);
  Program(card, {NEXT_BYTE});
  ASSERT_TRUE(Save(2));
  EXPECT_FALSE(m_ring.Has(0));
  ASSERT_TRUE(Load(1));
  EXPECT_EQ(ReadByte(card), FIRST_BYTE);
  EXPECT_EQ(Rollback::GetStorageMarks(Rollback::GetStorageParticipants(m_system)), *first);
}

class StorageRollbackGCIFolderTest : public StorageRollbackMemoryCardTest
{
protected:
  void ConfigureDevices() override
  {
    StorageRollbackMemoryCardTest::ConfigureDevices();
    Config::SetCurrent(Config::MAIN_SLOT_A, ExpansionInterface::EXIDeviceType::MemoryCardFolder);
    Config::SetCurrent(Config::SESSION_GCI_FOLDER_CURRENT_GAME_ONLY, false);
    const auto region = Config::ToGameCubeRegion(SConfig::GetInstance().m_region);
    const std::string folder = Config::GetGCIFolderPath(Slot::A, region);
    ASSERT_TRUE(File::CreateFullPath(folder + "/"));
    Memcard::DEntry entry;
    entry.m_gamecode = {'T', 'E', 'S', 'T'};
    entry.m_makercode = {'0', '1'};
    entry.m_filename[0] = 't';
    entry.m_block_count = SAVE_BLOCK_COUNT;
    std::array<u8, SAVE_BLOCK_COUNT * Memcard::BLOCK_SIZE> data;
    data.fill(ORIGINAL_GCI_BYTE);
    File::IOFile file(folder + "/test.gci", "wb");
    ASSERT_TRUE(file);
    ASSERT_TRUE(file.WriteBytes(&entry, sizeof(entry)));
    ASSERT_TRUE(file.WriteBytes(data.data(), data.size()));
  }
};

class StorageRollbackGameCubeTest : public StorageRollbackMemoryCardTest
{
protected:
  bool IsWii() const override { return false; }
};

TEST_F(StorageRollbackGameCubeTest, RewindsCardWithoutWiiNand)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(card);
  const auto first = Save(0);
  ASSERT_TRUE(first);
  EXPECT_FALSE((*first)[StorageId::WiiNand]);
  Program(card, {FIRST_BYTE});
  EXPECT_EQ(ReadByte(card), FIRST_BYTE);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card), ERASED);
}

// Enable with the keyframe fix. A joining machine has no local dirty-page history.
TEST_F(StorageRollbackGameCubeTest, DISABLED_StartsTrackingFromMatchingKeyframe)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(Save(0));
  Program(card, {FIRST_BYTE});
  Rollback::MachineImage image;
  ASSERT_TRUE(Rollback::SnapshotRing::Capture(m_system, &image, true));
  m_ring.Reset(m_system);

  // The card still contains the keyframe's data, but the local journal is gone.
  ASSERT_TRUE(m_ring.LoadImage(m_system, std::move(image), 1));
  Program(card, {NEXT_BYTE});
  ASSERT_TRUE(Save(2));  // Re-arm dirty-page tracking before revisiting the keyframe.
  ASSERT_TRUE(Load(1));
  EXPECT_EQ(ReadByte(card), FIRST_BYTE);
}

TEST_F(StorageRollbackGCIFolderTest, RewindsCardStateAndReplaysWrite)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(card);
  // Exercise the system area without touching the card identity or save data.
  constexpr u32 address = offsetof(Memcard::Header, m_unused_1);
  const u8 original = ReadByte(card, address);
  const auto first = Save(0);
  ASSERT_TRUE(first);
  Program(card, {FIRST_BYTE, NEXT_BYTE}, address);
  const auto second = Save(1);
  ASSERT_TRUE(second);
  EXPECT_EQ(ReadByte(card, address), FIRST_BYTE);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card, address), original);
  Program(card, {FIRST_BYTE, NEXT_BYTE}, address);
  EXPECT_EQ(Save(1), second);
}

TEST_F(StorageRollbackGCIFolderTest, RewindsExistingSaveData)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(card);
  EXPECT_EQ(ReadByte(card), ORIGINAL_GCI_BYTE);
  ASSERT_TRUE(Save(0));
  Program(card, {FIRST_BYTE});
  EXPECT_EQ(ReadByte(card), FIRST_BYTE);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card), ORIGINAL_GCI_BYTE);
}

TEST_F(StorageRollbackGCIFolderTest, PreservesRetiredWritesOnRemoval)
{
  CheckCardRemoval();
}

TEST_F(StorageRollbackGCIFolderTest, CopiesOnlyTouchedBlocks)
{
  const auto region = Config::ToGameCubeRegion(SConfig::GetInstance().m_region);
  const auto folder = Config::GetGCIFolderPath(Slot::A, region);
  Memcard::HeaderData header{};
  header.m_size_mb = Memcard::MBIT_SIZE_MEMORY_CARD_59;
  GCMemcardDirectory card(folder + "/", Slot::A, header, 0);
  GCMemcardDirectory::Undo undo{};
  card.SetRollbackTracking(true);
  card.BeginInterval(undo);
  const u8 value = 0x33;
  ASSERT_EQ(card.Write(SAVE_START, 1, &value), 1);
  ASSERT_EQ(card.Write(SAVE_START + 1, 1, &value), 1);
  ASSERT_EQ(undo.saves.size(), 1u);
  const auto& save = undo.saves.begin()->second;
  EXPECT_EQ(save.blocks.size(), 1u);
  EXPECT_FALSE(save.discarded);
  EXPECT_TRUE(undo.system_blocks.empty());
  card.ClearBlock(SECOND_SAVE_BLOCK);
  EXPECT_EQ(save.blocks.size(), 2u);
  card.RestoreInterval(undo);
  card.SetRollbackTracking(false);
  u8 restored = 0;
  ASSERT_EQ(card.Read(SECOND_SAVE_BLOCK, 1, &restored), 1);
  EXPECT_EQ(restored, ORIGINAL_GCI_BYTE);
}

TEST_F(StorageRollbackGCIFolderTest, DefersDiskWritesUntilTrackingStops)
{
  const auto folder = Config::GetGCIFolderPath(Slot::A, SConfig::GetInstance().m_region);
  Memcard::HeaderData header{};
  header.m_size_mb = Memcard::MBIT_SIZE_MEMORY_CARD_59;
  GCMemcardDirectory card(folder + "/", Slot::A, header, 0);
  const auto check_file = [&](u8 expected) {
    File::IOFile file(folder + "/test.gci", "rb");
    ASSERT_TRUE(file);
    ASSERT_TRUE(file.Seek(sizeof(Memcard::DEntry), File::SeekOrigin::Begin));
    u8 byte = 0;
    ASSERT_TRUE(file.ReadBytes(&byte, 1));
    EXPECT_EQ(byte, expected);
  };

  card.SetRollbackTracking(true);
  ASSERT_EQ(card.Write(SAVE_START, 1, &FIRST_BYTE), 1);
  card.FlushToFile();
  check_file(ORIGINAL_GCI_BYTE);
  card.SetRollbackTracking(false);
  card.FlushToFile();
  check_file(FIRST_BYTE);
}

TEST_F(StorageRollbackGCIFolderTest, RewindsWriteFollowedByDirectoryDeletion)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(Save(0));
  Program(card, {FIRST_BYTE});

  // Publish an empty directory with a newer update counter.
  Memcard::Directory empty;
  empty.m_update_counter = 10;
  empty.FixChecksums();
  Begin(card, PAGE_PROGRAM, FIRST_DIRECTORY);
  m_system.GetMemory().CopyToEmu(DMA_BUFFER, &empty, sizeof(empty));
  card->DMAWrite(DMA_BUFFER, sizeof(empty));
  card->SetCS(0);
  EXPECT_EQ(ReadByte(card), ERASED);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card), ORIGINAL_GCI_BYTE);
  EXPECT_EQ(ReadByte(card, FIRST_DIRECTORY), 'T');
}

TEST_F(StorageRollbackMemoryCardTest, ProgramWrapsWithinSector)
{
  auto* card = Card(Slot::A);
  ASSERT_TRUE(Save(0));
  Program(card, {FIRST_BYTE, NEXT_BYTE}, SECOND_SAVE_SECTOR - 1);
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_SECTOR - 1), FIRST_BYTE);
  EXPECT_EQ(ReadByte(card, SAVE_START), NEXT_BYTE);
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_SECTOR), ERASED);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_SECTOR - 1), ERASED);
  EXPECT_EQ(ReadByte(card, SAVE_START), ERASED);
}
}  // namespace
