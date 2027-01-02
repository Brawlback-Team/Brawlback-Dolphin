// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <string>

#include <gtest/gtest.h>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/ScopeGuard.h"
#include "Core/Config/SessionSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/GCMemcard/GCMemcardRaw.h"
#include "Core/HW/GCPad.h"
#include "Core/Rollback/GekkoRollback.h"
#include "Core/Rollback/Rollback.h"
#include "Core/Rollback/StorageRollback.h"

#include "MemoryCardRollbackTestBase.h"

namespace
{
using namespace MemoryCardTestUtils;
using Rollback::StorageId;

constexpr u32 SECOND_SAVE_SECTOR = SAVE_START + Memcard::SECTOR_SIZE;

void ExpectJournalEntries(StorageId id, const Rollback::StorageMarks& before,
                          const Rollback::StorageMarks& after, u64 count)
{
  SCOPED_TRACE(std::string(Rollback::StorageName(id)));
  ASSERT_TRUE(before[id]);
  ASSERT_TRUE(after[id]);
  EXPECT_EQ(*after[id], *before[id] + count);
}

TEST_F(StorageRollbackMemoryCardTest, LocksEXIDevicesDuringMatch)
{
  using namespace ExpansionInterface;
  auto& exi = m_system.GetExpansionInterface();
  auto& timing = m_system.GetCoreTiming();
  exi.GetChannel(SlotToEXIChannel(Slot::B))
      ->AddDevice(EXIDeviceType::None, SlotToEXIDevice(Slot::B));

  Rollback::GekkoSessionOptions options;
  options.stress_test = true;
  options.native_stress = true;
  ASSERT_TRUE(Rollback::StartGekkoSession("Card test", 1, 1, 1, {}, 0, 3, options));
  Common::ScopeGuard stop_session([] { Rollback::ShutdownGekkoSession(); });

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

TEST_F(StorageRollbackMemoryCardTest, RewindsBothCardsAndReplaysWrites)
{
  auto* a = Card(Slot::A);
  auto* b = Card(Slot::B);
  ASSERT_NE(b, nullptr);
  ASSERT_TRUE(b->IsPresent());
  const u8 original_a = ReadByte(a);
  const u8 original_next = ReadByte(a, SAVE_START + 1);
  const u8 original_b = ReadByte(b);
  const auto write_both_cards = [a, b] {
    Program(a, {FIRST_BYTE});
    Program(a, {NEXT_BYTE}, SAVE_START + 1);
    Program(a, {EXTRA_BYTE}, SECOND_SAVE_BLOCK);
    Program(b, {EXTRA_BYTE});
  };
  const auto expect_written_data = [a, b] {
    EXPECT_EQ(ReadByte(a), FIRST_BYTE);
    EXPECT_EQ(ReadByte(a, SAVE_START + 1), NEXT_BYTE);
    EXPECT_EQ(ReadByte(a, SECOND_SAVE_BLOCK), EXTRA_BYTE);
    EXPECT_EQ(ReadByte(b), EXTRA_BYTE);
  };

  const auto first = Save(0);
  ASSERT_TRUE(first);
  write_both_cards();
  const auto second = Save(1);
  ASSERT_TRUE(second);
  // A's first two writes share a block. Unequal marks expose swapped slots.
  ExpectJournalEntries(StorageId::GCNMemCardA, *first, *second, 2);
  ExpectJournalEntries(StorageId::GCNMemCardB, *first, *second, 1);
  expect_written_data();

  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(a), original_a);
  EXPECT_EQ(ReadByte(a, SAVE_START + 1), original_next);
  EXPECT_EQ(ReadByte(a, SECOND_SAVE_BLOCK), ERASED);
  EXPECT_EQ(ReadByte(b), original_b);
  write_both_cards();
  EXPECT_EQ(Save(1), second);
  expect_written_data();
}

TEST_F(StorageRollbackMemoryCardTest, RestoresCommandInProgress)
{
  auto* card = Card();
  Begin(card, PAGE_PROGRAM, SAVE_START);
  SendByte(card, FIRST_BYTE);
  // Snapshot the partially filled programming buffer, then replace the second byte on replay.
  ASSERT_TRUE(Save(0));
  SendByte(card, NEXT_BYTE);
  card->SetCS(0);
  // Overwrite the buffered first byte and address before restoring the partial command.
  Program(card, {NEXT_BYTE}, SECOND_SAVE_BLOCK);
  ASSERT_TRUE(Load(0));
  SendByte(card, EXTRA_BYTE);
  card->SetCS(0);
  EXPECT_EQ(ReadByte(card), FIRST_BYTE);
  EXPECT_EQ(ReadByte(card, SAVE_START + 1), EXTRA_BYTE);
}

TEST_F(StorageRollbackMemoryCardTest, StopBeforeFirstConfirmationRestoresBothCards)
{
  auto* a = Card(Slot::A);
  auto* b = Card(Slot::B);
  const u8 before_a = ReadByte(a);
  const u8 before_b = ReadByte(b);
  ASSERT_TRUE(Save(0));
  Program(a, {FIRST_BYTE});
  Program(b, {NEXT_BYTE});
  ASSERT_TRUE(Save(1));
  Program(a, {EXTRA_BYTE});

  // Snapshot key zero is Gekko's pre-frame snapshot. A zero journal mark is valid too.
  ResetRing(0);
  EXPECT_EQ(ReadByte(a), before_a);
  EXPECT_EQ(ReadByte(b), before_b);
}

TEST_F(StorageRollbackMemoryCardTest, RestartPreservesLiveCardWrites)
{
  Pad::Initialize();
  Common::ScopeGuard shutdown_pad([] { Pad::Shutdown(); });
  Rollback::GekkoSessionOptions options;
  options.stress_test = true;
  options.native_stress = true;
  ASSERT_TRUE(Rollback::StartGekkoSession("Card test", 1, 1, 1, {}, 0, 3, options));
  Common::ScopeGuard finish_storage([&] { Rollback::FinishGekkoStorageShutdown(m_system); });
  Common::ScopeGuard stop_session([] { Rollback::ShutdownGekkoSession(); });
  m_system.GetPPCState().npc = 0x80000004;
  Rollback::SignalVIBoundary(options.frame_boundary);
  Rollback::RunPendingVIBoundary(m_system);
  Program(Card(), {FIRST_BYTE});

  ASSERT_TRUE(Rollback::StartGekkoSession("Card test", 2, 1, 1, {}, 0, 3, options));
  EXPECT_EQ(ReadByte(Card()), FIRST_BYTE);
}

TEST_F(StorageRollbackMemoryCardTest, SessionStopDiscardsTheUnfinishedFrame)
{
  // Drive the actual session and VI boundary without a network or physical controller.
  Pad::Initialize();
  Common::ScopeGuard shutdown_pad([] { Pad::Shutdown(); });
  Rollback::GekkoSessionOptions options;
  options.stress_test = true;
  options.native_stress = true;
  ASSERT_TRUE(Rollback::StartGekkoSession("Card test", 1, 1, 1, {}, 0, 3, options));
  Common::ScopeGuard finish_storage([&] { Rollback::FinishGekkoStorageShutdown(m_system); });
  Common::ScopeGuard stop_session([] { Rollback::ShutdownGekkoSession(); });
  m_system.GetPPCState().npc = 0x80000004;
  Rollback::SignalVIBoundary(options.frame_boundary);
  Rollback::RunPendingVIBoundary(m_system);
  Program(Card(), {FIRST_BYTE});
  Rollback::SignalVIBoundary(options.frame_boundary);
  Rollback::RunPendingVIBoundary(m_system);
  Program(Card(), {NEXT_BYTE});
  ASSERT_EQ(ReadByte(Card()), NEXT_BYTE);

  stop_session.Exit();
  EXPECT_EQ(ReadByte(Card()), NEXT_BYTE);
  Program(Card(), {EXTRA_BYTE});
  Rollback::ShutdownGekkoSession();  // A second stop must preserve the original marks.
  EXPECT_FALSE(Rollback::StartGekkoSession("Card test", 2, 1, 1, {}, 0, 3, options));
  finish_storage.Exit();
  EXPECT_EQ(ReadByte(Card()), FIRST_BYTE);
  ASSERT_TRUE(Rollback::StartGekkoSession("Card test", 2, 1, 1, {}, 0, 3, options));
  Rollback::ShutdownGekkoSession();
}

TEST_F(StorageRollbackMemoryCardTest, RestoresErasedBlock)
{
  auto* card = Card();
  Program(card, {FIRST_BYTE});
  ASSERT_TRUE(Save(0));
  EraseBlock(card);
  EXPECT_EQ(ReadByte(card), ERASED);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card), FIRST_BYTE);
}

TEST_F(StorageRollbackMemoryCardTest, RewindsChipEraseIncludingLastBlock)
{
  constexpr u8 chip_erase = 0xf4;
  constexpr u32 last_byte = Memcard::MBIT_SIZE_MEMORY_CARD_59 * Memcard::BYTES_PER_MBIT - 1;
  auto* card = Card();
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
  auto* card = Card();
  // Start one byte before the boundary so a two-byte DMA touches both blocks.
  constexpr u32 address = SECOND_SAVE_BLOCK - 1;
  const u8 before_first = ReadByte(card, address);
  const u8 before_second = ReadByte(card, SECOND_SAVE_BLOCK);
  const auto first = Save(0);
  ASSERT_TRUE(first);
  Begin(card, PAGE_PROGRAM, address);
  constexpr std::array data{FIRST_BYTE, NEXT_BYTE};
  m_system.GetMemory().CopyToEmu(DMA_BUFFER, data.data(), data.size());
  card->DMAWrite(DMA_BUFFER, static_cast<u32>(data.size()));
  const auto second = Save(1);
  ASSERT_TRUE(second);
  ExpectJournalEntries(StorageId::GCNMemCardA, *first, *second, 2);
  EXPECT_EQ(ReadByte(card, address), FIRST_BYTE);
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_BLOCK), NEXT_BYTE);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card, address), before_first);
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_BLOCK), before_second);
}

TEST_F(StorageRollbackMemoryCardTest, RewindsOldestRetainedCardSnapshot)
{
  auto* card = Card();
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

class StorageRollbackGameCubeTest : public StorageRollbackMemoryCardTest
{
protected:
  bool IsWii() const override { return false; }

  void ConfigureDevices() override
  {
    StorageRollbackMemoryCardTest::ConfigureDevices();
    Config::SetCurrent(Config::MAIN_SLOT_B, ExpansionInterface::EXIDeviceType::None);
    auto card = Memcard::GCMemcard::Create(m_raw_path, {}, Memcard::MBIT_SIZE_MEMORY_CARD_59, false,
                                           0, 0, 0);
    ASSERT_TRUE(card);
  }
};

TEST_F(StorageRollbackGameCubeTest, RewindsCardWithoutWiiNand)
{
  auto* card = Card();
  const auto first = Save(0);
  ASSERT_TRUE(first);
  EXPECT_FALSE((*first)[StorageId::WiiNand]);
  EXPECT_FALSE((*first)[StorageId::GCNMemCardB]);

  // The second byte wraps to the start of the same sector.
  Program(card, {FIRST_BYTE, NEXT_BYTE}, SECOND_SAVE_SECTOR - 1);
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_SECTOR - 1), FIRST_BYTE);
  EXPECT_EQ(ReadByte(card, SAVE_START), NEXT_BYTE);
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_SECTOR), ERASED);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card, SECOND_SAVE_SECTOR - 1), ERASED);
  EXPECT_EQ(ReadByte(card, SAVE_START), ERASED);
}

TEST_F(StorageRollbackGameCubeTest, ReadOnlySessionPreservesRawCard)
{
  CheckReadOnlySave(m_raw_path);
}

class WritableRawCardTest : public StorageRollbackGameCubeTest
{
protected:
  void ConfigureDevices() override
  {
    StorageRollbackGameCubeTest::ConfigureDevices();
    Config::SetCurrent(Config::SESSION_SAVE_DATA_WRITABLE, true);
  }
};

TEST_F(WritableRawCardTest, StopFlushesOnlyConfirmedWrites)
{
  using namespace ExpansionInterface;
  ASSERT_TRUE(Save(0));
  Program(Card(), {FIRST_BYTE});
  ASSERT_TRUE(Save(1));
  Program(Card(), {NEXT_BYTE});
  ASSERT_TRUE(Save(2));
  Program(Card(), {EXTRA_BYTE}, SECOND_SAVE_BLOCK);

  ResetRing(1);
  auto* channel = m_system.GetExpansionInterface().GetChannel(SlotToEXIChannel(Slot::A));
  channel->AddDevice(EXIDeviceType::None, SlotToEXIDevice(Slot::A));
  std::string persisted;
  ASSERT_TRUE(File::ReadFileToString(m_raw_path, persisted));
  ASSERT_GT(persisted.size(), SECOND_SAVE_BLOCK);
  EXPECT_EQ(static_cast<u8>(persisted[SAVE_START]), FIRST_BYTE);
  EXPECT_EQ(static_cast<u8>(persisted[SECOND_SAVE_BLOCK]), ERASED);
}

TEST_F(WritableRawCardTest, FailedRestoreKeepsDiskUnchangedOnDetach)
{
  using namespace ExpansionInterface;
  std::string original;
  ASSERT_TRUE(File::ReadFileToString(m_raw_path, original));
  const auto initial = Save(0);
  ASSERT_TRUE(initial);
  Program(Card(), {FIRST_BYTE});
  ASSERT_TRUE(Save(1));
  Program(Card(), {NEXT_BYTE});
  ASSERT_TRUE(Save(2));
  ASSERT_FALSE(m_ring.Has(0));

  // The initial mark has expired. Retrying at the oldest retained mark would flush FIRST_BYTE.
  auto marks = m_ring.Reset(m_system, 2);
  marks[StorageId::GCNMemCardA] = (*initial)[StorageId::GCNMemCardA];
  const auto errors = Rollback::StopStorageTracking(m_system, marks);
  ASSERT_TRUE(errors[StorageId::GCNMemCardA]);
  auto* storage = Rollback::GetStorageParticipants(m_system)[StorageId::GCNMemCardA];
  ASSERT_NE(storage, nullptr);
  EXPECT_FALSE(storage->TakeRollbackError());
  EXPECT_TRUE(storage->HasRollbackRestoreFailure());

  auto* channel = m_system.GetExpansionInterface().GetChannel(SlotToEXIChannel(Slot::A));
  channel->AddDevice(EXIDeviceType::None, SlotToEXIDevice(Slot::A));
  std::string persisted;
  ASSERT_TRUE(File::ReadFileToString(m_raw_path, persisted));
  EXPECT_TRUE(persisted == original) << "Detaching the card changed its on-disk contents";
}

TEST(StorageRollbackRawBackendTest, DefersDiskWritesUntilTrackingStops)
{
  const std::string folder = File::CreateTempDir();
  ASSERT_FALSE(folder.empty());
  Config::Init();
  Common::ScopeGuard cleanup([&] {
    Config::Shutdown();
    File::DeleteDirRecursively(folder);
  });
  Config::SetCurrent(Config::SESSION_SAVE_DATA_WRITABLE, true);
  const std::string path = folder + "/card.raw";
  constexpr u16 size = Memcard::MBIT_SIZE_MEMORY_CARD_59;
  ASSERT_TRUE(Memcard::GCMemcard::Create(path, {}, size, false, 0, 0, 0));
  std::string original;
  ASSERT_TRUE(File::ReadFileToString(path, original));
  ASSERT_GT(original.size(), SAVE_START);
  ASSERT_EQ(static_cast<u8>(original[SAVE_START]), ERASED);

  // Destruction wakes and joins the real flush thread without waiting for its 15-second timer.
  const auto write_and_flush = [&](bool stop_tracking) {
    MemoryCard card(path, Slot::A, size);
    card.SetRollbackTracking(true);
    ASSERT_EQ(card.Write(SAVE_START, 1, &FIRST_BYTE), 1);
    u8 value = 0;
    ASSERT_EQ(card.Read(SAVE_START, 1, &value), 1);
    ASSERT_EQ(value, FIRST_BYTE);
    if (stop_tracking)
      card.SetRollbackTracking(false);
  };

  ASSERT_NO_FATAL_FAILURE(write_and_flush(false));
  std::string persisted;
  ASSERT_TRUE(File::ReadFileToString(path, persisted));
  EXPECT_EQ(persisted, original);

  // Positive control: the same write must reach disk once rollback releases the card.
  ASSERT_NO_FATAL_FAILURE(write_and_flush(true));
  original[SAVE_START] = FIRST_BYTE;
  ASSERT_TRUE(File::ReadFileToString(path, persisted));
  EXPECT_EQ(persisted, original);
}

}  // namespace
