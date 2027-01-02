// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstddef>
#include <optional>
#include <string>

#include <gtest/gtest.h>

#include "Common/FileUtil.h"
#include "Common/IOFile.h"
#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"
#include "Core/HW/GCMemcard/GCMemcardDirectory.h"

#include "MemoryCardRollbackTestBase.h"

namespace
{
using namespace MemoryCardTestUtils;

constexpr u16 SAVE_BLOCK_COUNT = 8;
constexpr u32 FIRST_DIRECTORY =
    static_cast<u32>(Memcard::SystemBlock::DirectoryA) * Memcard::BLOCK_SIZE;
constexpr u8 ORIGINAL_GCI_BYTE = 0x7a;

void CreateGCISave(const std::string& path)
{
  Memcard::DEntry entry;
  entry.m_gamecode = {'T', 'E', 'S', 'T'};
  entry.m_makercode = {'0', '1'};
  entry.m_filename = {'t'};
  entry.m_block_count = SAVE_BLOCK_COUNT;
  std::array<u8, SAVE_BLOCK_COUNT * Memcard::BLOCK_SIZE> data;
  data.fill(ORIGINAL_GCI_BYTE);
  File::IOFile file(path, "wb");
  ASSERT_TRUE(file);
  ASSERT_TRUE(file.WriteBytes(&entry, sizeof(entry)));
  ASSERT_TRUE(file.WriteBytes(data.data(), data.size()));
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
    m_save_path = folder + "/test.gci";
    CreateGCISave(m_save_path);
  }

  std::string m_save_path;

  void WriteSystemBlock(Memcard::SystemBlock block, const auto& data)
  {
    static_assert(sizeof(data) == Memcard::BLOCK_SIZE);
    auto* card = Card();
    Begin(card, PAGE_PROGRAM, static_cast<u32>(block) * Memcard::BLOCK_SIZE);
    m_system.GetMemory().CopyToEmu(DMA_BUFFER, &data, sizeof(data));
    card->DMAWrite(DMA_BUFFER, sizeof(data));
    card->SetCS(0);
  }

  void PublishDirectory(Memcard::Directory& directory)
  {
    directory.m_update_counter = directory.m_update_counter + 1;
    directory.FixChecksums();
    WriteSystemBlock(Memcard::SystemBlock::DirectoryA, directory);
  }

  u32 RelocateSave()
  {
    auto* card = Card();
    Memcard::Directory directory;
    Begin(card, READ_ARRAY, FIRST_DIRECTORY);
    card->DMARead(DMA_BUFFER, sizeof(directory));
    m_system.GetMemory().CopyFromEmu(&directory, DMA_BUFFER, sizeof(directory));
    card->SetCS(0);

    // Reserve the original range and move the save to the next contiguous range.
    Memcard::BlockAlloc bat(Memcard::MBIT_SIZE_MEMORY_CARD_59);
    bat.AssignBlocksContiguous(SAVE_BLOCK_COUNT);
    const u16 start = bat.AssignBlocksContiguous(SAVE_BLOCK_COUNT);
    bat.m_update_counter = bat.m_update_counter + 1;
    bat.FixChecksums();
    WriteSystemBlock(Memcard::SystemBlock::BlockAllocationTableA, bat);
    directory.m_dir_entries[0].m_first_block = start;
    PublishDirectory(directory);
    return start * Memcard::BLOCK_SIZE;
  }
};

TEST_F(StorageRollbackGCIFolderTest, RewindsCardStateAndReplaysWrite)
{
  auto* card = Card();
  // Update the header and save data in the same journal interval.
  constexpr u32 address = offsetof(Memcard::Header, m_unused_1);
  const u8 original = ReadByte(card, address);
  const u8 original_next = ReadByte(card, address + 1);
  const auto write = [card] {
    Program(card, {FIRST_BYTE, NEXT_BYTE}, address);
    Program(card, {NEXT_BYTE});
  };
  const auto expect_written_data = [card] {
    EXPECT_EQ(ReadByte(card, address), FIRST_BYTE);
    EXPECT_EQ(ReadByte(card, address + 1), NEXT_BYTE);
    EXPECT_EQ(ReadByte(card), NEXT_BYTE);
  };

  EXPECT_EQ(ReadByte(card), ORIGINAL_GCI_BYTE);
  ASSERT_TRUE(Save(0));
  write();
  const auto second = Save(1);
  ASSERT_TRUE(second);
  expect_written_data();

  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card, address), original);
  EXPECT_EQ(ReadByte(card, address + 1), original_next);
  EXPECT_EQ(ReadByte(card), ORIGINAL_GCI_BYTE);
  write();
  EXPECT_EQ(Save(1), second);
  expect_written_data();
}

TEST_F(StorageRollbackGCIFolderTest, ReadOnlySessionPreservesGCIFile)
{
  CheckReadOnlySave(m_save_path);
}

TEST_F(StorageRollbackGCIFolderTest, RelocationPreservesUnflushedData)
{
  auto* card = Card();
  ASSERT_TRUE(Save(0));
  Program(card, {FIRST_BYTE});
  ASSERT_TRUE(Save(1));

  const u32 new_address = RelocateSave();
  EXPECT_EQ(ReadByte(card, new_address), FIRST_BYTE);
  ASSERT_TRUE(Load(1));
  EXPECT_EQ(ReadByte(card), FIRST_BYTE);
}

TEST_F(StorageRollbackGCIFolderTest, RewindsWriteFollowedByDirectoryDeletion)
{
  auto* card = Card();
  ASSERT_TRUE(Save(0));
  Program(card, {FIRST_BYTE});

  Memcard::Directory empty;
  PublishDirectory(empty);
  EXPECT_EQ(ReadByte(card), ERASED);
  ASSERT_TRUE(Load(0));
  EXPECT_EQ(ReadByte(card), ORIGINAL_GCI_BYTE);
  EXPECT_EQ(ReadByte(card, FIRST_DIRECTORY), 'T');
}

class WritableGCIFolderTest : public StorageRollbackGCIFolderTest
{
protected:
  void ConfigureDevices() override
  {
    StorageRollbackGCIFolderTest::ConfigureDevices();
    Config::SetCurrent(Config::SESSION_SAVE_DATA_WRITABLE, true);
  }
};

TEST_F(WritableGCIFolderTest, StopUndoesPredictedDeletionBeforeFlushing)
{
  using namespace ExpansionInterface;
  ASSERT_TRUE(Save(0));
  Program(Card(), {FIRST_BYTE});
  ASSERT_TRUE(Save(1));
  Memcard::Directory empty;
  PublishDirectory(empty);
  ASSERT_EQ(ReadByte(Card()), ERASED);
  ASSERT_TRUE(Save(2));

  ResetRing(1);
  auto* channel = m_system.GetExpansionInterface().GetChannel(SlotToEXIChannel(Slot::A));
  channel->AddDevice(EXIDeviceType::None, SlotToEXIDevice(Slot::A));
  EXPECT_FALSE(File::Exists(m_save_path + ".deleted"));
  std::string persisted;
  ASSERT_TRUE(File::ReadFileToString(m_save_path, persisted));
  ASSERT_GT(persisted.size(), sizeof(Memcard::DEntry));
  EXPECT_EQ(static_cast<u8>(persisted[sizeof(Memcard::DEntry)]), FIRST_BYTE);
}

// Exercise the folder backend directly, without booting an emulated EXI device.
class StorageRollbackGCIBackendTest : public testing::Test
{
protected:
  void SetUp() override
  {
    Config::Init();
    ASSERT_FALSE(m_folder.empty());
    Config::SetCurrent(Config::SESSION_GCI_FOLDER_CURRENT_GAME_ONLY, false);
    ASSERT_NO_FATAL_FAILURE(CreateGCISave(m_path));
    OpenCard();
  }

  void OpenCard()
  {
    Memcard::HeaderData header{};
    header.m_size_mb = Memcard::MBIT_SIZE_MEMORY_CARD_59;
    m_card.emplace(m_folder + "/", Slot::A, header, 0);
    m_card->SetRollbackTracking(true);
    ASSERT_EQ(
        m_card->Read(FIRST_DIRECTORY, sizeof(m_directory), reinterpret_cast<u8*>(&m_directory)),
        static_cast<s32>(sizeof(m_directory)));
  }

  void TearDown() override
  {
    m_card.reset();
    Config::Shutdown();
    if (!m_folder.empty())
      File::DeleteDirRecursively(m_folder);
  }

  void ExpectCardByte(u8 expected, u32 address = SAVE_START)
  {
    u8 value = 0;
    ASSERT_EQ(m_card->Read(address, 1, &value), 1);
    EXPECT_EQ(value, expected) << "Card address " << address;
  }

  void ExpectDiskByte(u8 expected)
  {
    File::IOFile file(m_path, "rb");
    ASSERT_TRUE(file);
    ASSERT_TRUE(file.Seek(sizeof(Memcard::DEntry), File::SeekOrigin::Begin));
    u8 byte = 0;
    ASSERT_TRUE(file.ReadBytes(&byte, 1));
    EXPECT_EQ(byte, expected);
  }

  void StopTrackingAndFlush()
  {
    m_card->SetRollbackTracking(false);
    m_card->FlushToFile();
  }

  void PublishEntry(const Memcard::DEntry& entry)
  {
    m_directory.m_dir_entries[0] = entry;
    m_directory.m_update_counter = m_directory.m_update_counter + 1;
    m_directory.FixChecksums();
    ASSERT_EQ(m_card->Write(FIRST_DIRECTORY, sizeof(m_directory),
                            reinterpret_cast<const u8*>(&m_directory)),
              static_cast<s32>(sizeof(m_directory)));
  }

  void PublishUnwrittenSave()
  {
    const auto original = m_directory.m_dir_entries[0];
    PublishEntry({});
    PublishEntry(original);
  }

  void RecreateSave()
  {
    ASSERT_NO_FATAL_FAILURE(PublishUnwrittenSave());
    ASSERT_EQ(m_card->Write(SAVE_START, 1, &FIRST_BYTE), 1);
  }

  void BlockDeletionBackups()
  {
    ASSERT_TRUE(File::CreateDir(m_path + ".deleted"));
    for (int i = 1; i <= 10; ++i)
      ASSERT_TRUE(File::CreateDir(m_path + ".deleted." + std::to_string(i)));
  }

  const std::string m_folder = File::CreateTempDir();
  const std::string m_path = m_folder + "/01-TEST-t.gci";
  std::optional<GCMemcardDirectory> m_card;
  Memcard::Directory m_directory;
};

TEST_F(StorageRollbackGCIBackendTest, CopiesOnlyTouchedBlocks)
{
  GCMemcardDirectory::Undo undo{};
  m_card->BeginInterval(undo);
  ASSERT_EQ(m_card->Write(SAVE_START, 1, &FIRST_BYTE), 1);
  ASSERT_EQ(m_card->Write(SAVE_START + 1, 1, &NEXT_BYTE), 1);
  ASSERT_EQ(undo.saves.size(), 1u);
  const auto& save = undo.saves.begin()->second;
  EXPECT_EQ(save.blocks.size(), 1u);
  EXPECT_FALSE(save.discarded);
  EXPECT_TRUE(undo.system_blocks.empty());

  m_card->ClearBlock(SECOND_SAVE_BLOCK);
  EXPECT_EQ(save.blocks.size(), 2u);
  m_card->RestoreInterval(undo);
  ExpectCardByte(ORIGINAL_GCI_BYTE, SECOND_SAVE_BLOCK);
}

TEST_F(StorageRollbackGCIBackendTest, DefersDiskWritesUntilTrackingStops)
{
  ASSERT_EQ(m_card->Write(SAVE_START, 1, &FIRST_BYTE), 1);
  m_card->FlushToFile();
  ExpectDiskByte(ORIGINAL_GCI_BYTE);

  StopTrackingAndFlush();
  ExpectDiskByte(FIRST_BYTE);
}

TEST_F(StorageRollbackGCIBackendTest, UnwrittenSaveDoesNotCreateFile)
{
  ASSERT_NO_FATAL_FAILURE(PublishUnwrittenSave());
  StopTrackingAndFlush();
  EXPECT_TRUE(File::IsFile(m_path + ".deleted"));
  EXPECT_FALSE(File::Exists(m_path));
}

TEST_F(StorageRollbackGCIBackendTest, ReadingUnwrittenSaveDoesNotCreateFile)
{
  ASSERT_NO_FATAL_FAILURE(PublishUnwrittenSave());
  // EXI only opens a journal interval on the first write.
  ExpectCardByte(ERASED);
  StopTrackingAndFlush();
  EXPECT_TRUE(File::IsFile(m_path + ".deleted"));
  EXPECT_FALSE(File::Exists(m_path));
}

TEST_F(StorageRollbackGCIBackendTest, RewoundFirstWriteDoesNotCreateFile)
{
  ASSERT_NO_FATAL_FAILURE(PublishUnwrittenSave());
  GCMemcardDirectory::Undo undo{};
  m_card->BeginInterval(undo);
  ASSERT_EQ(m_card->Write(SAVE_START, 1, &FIRST_BYTE), 1);
  ExpectCardByte(FIRST_BYTE);
  m_card->RestoreInterval(undo);
  StopTrackingAndFlush();
  EXPECT_TRUE(File::IsFile(m_path + ".deleted"));
  EXPECT_FALSE(File::Exists(m_path));
}

TEST_F(StorageRollbackGCIBackendTest, RewoundDeletionDoesNotReachDisk)
{
  GCMemcardDirectory::Undo undo{};
  m_card->BeginInterval(undo);
  PublishEntry({});
  ExpectCardByte(ERASED, FIRST_DIRECTORY);

  m_card->RestoreInterval(undo);
  StopTrackingAndFlush();
  ExpectDiskByte(ORIGINAL_GCI_BYTE);
  EXPECT_FALSE(File::Exists(m_path + ".deleted"));
}

TEST_F(StorageRollbackGCIBackendTest, ReusingDeletedSlotDoesNotReloadDeletedSave)
{
  auto replacement = m_directory.m_dir_entries[0];
  replacement.m_filename[0] = 'b';

  PublishEntry({});
  m_card->FlushToFile();
  PublishEntry(replacement);
  ExpectCardByte(ERASED);

  ASSERT_EQ(m_card->Write(SAVE_START, 1, &FIRST_BYTE), 1);
  StopTrackingAndFlush();
  EXPECT_TRUE(File::Exists(m_path + ".deleted"));
}

TEST_F(StorageRollbackGCIBackendTest, FailedDeletionOutsideRollbackReleasesSlot)
{
  m_card->SetRollbackTracking(false);
  ASSERT_NO_FATAL_FAILURE(BlockDeletionBackups());
  auto replacement = m_directory.m_dir_entries[0];
  replacement.m_filename[0] = 'b';

  PublishEntry({});
  m_card->FlushToFile();
  PublishEntry(replacement);
  ExpectCardByte(ERASED);
  ASSERT_EQ(m_card->Write(SAVE_START, 1, &FIRST_BYTE), 1);
  m_card->FlushToFile();
  ExpectDiskByte(ORIGINAL_GCI_BYTE);
  EXPECT_TRUE(File::IsFile(m_folder + "/01-TEST-b.gci"));
}

TEST_F(StorageRollbackGCIBackendTest, BlockedBackupDoesNotMaskRecreatedSave)
{
  ASSERT_TRUE(File::CreateDir(m_path + ".deleted"));
  ASSERT_NO_FATAL_FAILURE(RecreateSave());
  StopTrackingAndFlush();
  EXPECT_TRUE(File::IsDirectory(m_path + ".deleted"));
  EXPECT_TRUE(File::IsFile(m_path + ".deleted.1"));
  ASSERT_NO_FATAL_FAILURE(OpenCard());
  ExpectCardByte(FIRST_BYTE);
}

TEST_F(StorageRollbackGCIBackendTest, FailedDeletionRetriesBeforeWritingReplacement)
{
  ASSERT_NO_FATAL_FAILURE(RecreateSave());
  ASSERT_NO_FATAL_FAILURE(BlockDeletionBackups());
  StopTrackingAndFlush();
  ExpectDiskByte(ORIGINAL_GCI_BYTE);
  EXPECT_FALSE(File::Exists(m_folder + "/01-TEST-t0.gci"));

  ASSERT_TRUE(File::DeleteDir(m_path + ".deleted"));
  m_card->FlushToFile();
  EXPECT_TRUE(File::IsFile(m_path + ".deleted"));
  ExpectDiskByte(FIRST_BYTE);
  ASSERT_NO_FATAL_FAILURE(OpenCard());
  ExpectCardByte(FIRST_BYTE);
}

}  // namespace
