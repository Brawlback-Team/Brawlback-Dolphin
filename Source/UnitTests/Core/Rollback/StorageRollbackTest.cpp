// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <optional>
#include <string>

#include <gtest/gtest.h>

#include "AudioCommon/AudioCommon.h"
#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/WindowSystemInfo.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/DSPEmulator.h"
#include "Core/HW/DSP.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/HW.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/FS/HostBackend/FS.h"
#include "Core/IOS/IOS.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/Rollback/GekkoRollback.h"
#include "Core/Rollback/Rollback.h"
#include "Core/Rollback/StorageRollback.h"
#include "Core/System.h"
#include "Core/WiiRoot.h"
#include "StorageRollbackTestBase.h"
#include "UICommon/UICommon.h"
#include "VideoCommon/VideoBackendBase.h"

namespace
{
using Rollback::StorageId;
using namespace IOS::HLE::FS;

constexpr Modes MODES{Mode::ReadWrite, Mode::None, Mode::None};

TEST(StorageRollbackMarksTest, IncludesLastSlotAndDistinguishesZeroFromAbsent)
{
  Rollback::StorageMarks marks{};
  marks[StorageId::WiiNand] = 5;
  const auto without_card = marks;

  marks[StorageId::GCNMemCardB] = 0;
  EXPECT_NE(marks, without_card);
  EXPECT_EQ(Rollback::FormatStorageMarks(marks), "WiiNand=5, GCNMemCardB=0");
}

class StorageRollbackFileSystemTest : public testing::Test
{
protected:
  void SetUp() override
  {
    ASSERT_FALSE(m_root.empty());
    m_fs.emplace(m_root);
    ASSERT_EQ(m_fs->CreateDirectory(0, 0, "/tmp", 0, MODES), ResultCode::Success);
  }

  void TearDown() override
  {
    m_fs.reset();
    if (!m_root.empty())
      File::DeleteDirRecursively(m_root);
  }

  bool Save() { return DoState(PointerWrap::Mode::Write); }
  bool Load() { return DoState(PointerWrap::Mode::Read); }

  std::optional<HostFileSystem> m_fs;

private:
  bool DoState(PointerWrap::Mode mode)
  {
    Rollback::SnapshotScope scope;
    u8* ptr = m_snapshot.data();
    PointerWrap state(&ptr, m_snapshot.size(), mode);
    m_fs->DoState(state);
    return !m_fs->TakeRollbackError() &&
           (mode == PointerWrap::Mode::Write ? state.IsWriteMode() : state.IsReadMode());
  }

  const std::string m_root = File::CreateTempDir();
  std::array<u8, 65536> m_snapshot{};
};

TEST_F(StorageRollbackFileSystemTest, RestoresOverwrittenBytesOnRepeatedRewinds)
{
  ASSERT_EQ(m_fs->CreateFile(0, 0, "/tmp/f", 0, MODES), ResultCode::Success);
  auto file = m_fs->OpenFile(0, 0, "/tmp/f", Mode::ReadWrite);
  ASSERT_TRUE(file.has_value());
  const std::array<u8, 3> original{1, 2, 3};
  const std::array<u8, 3> changed{4, 5, 6};
  ASSERT_TRUE(file->Write(original.data(), original.size()).has_value());
  ASSERT_TRUE(file->Seek(0, SeekMode::Set).has_value());
  ASSERT_TRUE(Save());

  for (int attempt = 0; attempt < 2; ++attempt)
  {
    ASSERT_TRUE(file->Seek(0, SeekMode::Set).has_value());
    ASSERT_TRUE(file->Write(changed.data(), changed.size()).has_value());
    ASSERT_TRUE(Load());
    std::array<u8, 3> restored{};
    ASSERT_TRUE(file->Read(restored.data(), restored.size()).has_value());
    EXPECT_EQ(restored, original);
  }
}

TEST_F(StorageRollbackFileSystemTest, RestoresOpenFileOffset)
{
  ASSERT_EQ(m_fs->CreateFile(0, 0, "/tmp/f", 0, MODES), ResultCode::Success);
  auto file = m_fs->OpenFile(0, 0, "/tmp/f", Mode::ReadWrite);
  ASSERT_TRUE(file.has_value());
  const u8 byte = 1;
  ASSERT_TRUE(file->Write(&byte, 1).has_value());
  ASSERT_TRUE(Save());
  ASSERT_TRUE(file->Seek(0, SeekMode::Set).has_value());

  ASSERT_TRUE(Load());
  const auto status = file->GetStatus();
  ASSERT_TRUE(status.has_value());
  EXPECT_EQ(status->offset, 1u);
}

TEST_F(StorageRollbackFileSystemTest, RemovesFilesCreatedAfterSnapshot)
{
  ASSERT_TRUE(Save());
  const u64 mark = m_fs->LastRollbackMark();
  ASSERT_EQ(m_fs->CreateFile(0, 0, "/tmp/new", 0, MODES), ResultCode::Success);
  m_fs->TrimRollbackHistory(mark);

  ASSERT_TRUE(Load());
  EXPECT_FALSE(m_fs->GetMetadata(0, 0, "/tmp/new").has_value());
}

class StorageRollbackTest : public StorageRollbackTestBase
{
protected:
  void PrepareMissingNandFile()
  {
    ASSERT_EQ(m_fs->CreateFile(0, 0, "/tmp/restore", 0, MODES), ResultCode::Success);
    ASSERT_TRUE(Save(0));
    {
      auto file = m_fs->OpenFile(0, 0, "/tmp/restore", Mode::ReadWrite);
      ASSERT_TRUE(file);
      constexpr u8 byte = 1;
      ASSERT_TRUE(file->Write(&byte, 1));
    }

    // Simulate a host file disappearing before the journal can restore its original size.
    const auto& root = static_cast<HostFileSystem*>(m_fs)->HostRoot();
    ASSERT_TRUE(File::Rename(root + "/tmp/restore", root + "/tmp/moved"));
  }
};

TEST_F(StorageRollbackTest, DistinguishesInitialMarkFromAbsentCard)
{
  const auto initial = Save(0);
  ASSERT_TRUE(initial);
  EXPECT_EQ((*initial)[StorageId::WiiNand], 0u);
  EXPECT_FALSE((*initial)[StorageId::GCNMemCardA]);
}

TEST_F(StorageRollbackTest, StopKeepsConfirmedNandDataAndUndoesOpenFileWrites)
{
  ASSERT_TRUE(Save(0));
  ASSERT_EQ(m_fs->CreateFile(0, 0, "/tmp/kept", 0, MODES), ResultCode::Success);
  auto file = m_fs->OpenFile(0, 0, "/tmp/kept", Mode::ReadWrite);
  ASSERT_TRUE(file);
  constexpr u8 confirmed = 0x42;
  ASSERT_TRUE(file->Write(&confirmed, 1));
  ASSERT_TRUE(Save(1));

  ASSERT_TRUE(file->Seek(0, SeekMode::Set));
  constexpr std::array<u8, 2> predicted{1, 2};
  ASSERT_TRUE(file->Write(predicted.data(), predicted.size()));
  ASSERT_TRUE(Save(2));
  ASSERT_FALSE(m_ring.Has(0));
  // An open file created in the unfinished frame must not be recreated during shutdown.
  ASSERT_EQ(m_fs->CreateFile(0, 0, "/tmp/late", 0, MODES), ResultCode::Success);
  auto late = m_fs->OpenFile(0, 0, "/tmp/late", Mode::ReadWrite);
  ASSERT_TRUE(late);
  const auto marks = m_ring.Reset(m_system, 1);
  // Writes before the CPU loop returns are still journaled.
  ASSERT_TRUE(late->Write(&confirmed, 1));
  Rollback::StopStorageTracking(m_system, marks);

  EXPECT_FALSE(m_fs->GetMetadata(0, 0, "/tmp/late"));
  EXPECT_FALSE(late->GetStatus());
  EXPECT_FALSE(file->GetStatus());
  auto restored_file = m_fs->OpenFile(0, 0, "/tmp/kept", Mode::Read);
  ASSERT_TRUE(restored_file);
  EXPECT_FALSE(file->GetStatus());
  EXPECT_FALSE(late->GetStatus());
  const auto status = restored_file->GetStatus();
  ASSERT_TRUE(status);
  EXPECT_EQ(status->size, 1u);
  EXPECT_EQ(status->offset, 0u);
  u8 restored = 0;
  ASSERT_TRUE(restored_file->Read(&restored, 1));
  EXPECT_EQ(restored, confirmed);
}

TEST_F(StorageRollbackTest, ShutdownReportsFailedNandRestore)
{
  ASSERT_NO_FATAL_FAILURE(PrepareMissingNandFile());
  const auto errors = Rollback::StopStorageTracking(m_system, m_ring.Reset(m_system, 0));
  EXPECT_TRUE(errors[StorageId::WiiNand]);
  EXPECT_FALSE(errors[StorageId::GCNMemCardA]);
  EXPECT_FALSE(errors[StorageId::GCNMemCardB]);
}

TEST_F(StorageRollbackTest, FailedNandRestoreSurvivesSessionReplacement)
{
  ASSERT_NO_FATAL_FAILURE(PrepareMissingNandFile());
  ASSERT_FALSE(Load(0));
  auto& nand = *static_cast<HostFileSystem*>(m_fs);
  EXPECT_FALSE(nand.TakeRollbackError());  // Load already reported the immediate error.

  // Replacing a session releases tracking without rewinding the live NAND.
  const auto marks = m_ring.Reset(m_system, 0);
  ASSERT_TRUE(marks[StorageId::WiiNand]);
  const auto errors = Rollback::StopStorageTracking(m_system, {});
  EXPECT_TRUE(errors[StorageId::WiiNand]);
  EXPECT_FALSE(Rollback::FinishGekkoStorageShutdown(m_system));

  const auto& root = nand.HostRoot();
  ASSERT_TRUE(File::Rename(root + "/tmp/moved", root + "/tmp/restore"));
  ASSERT_TRUE(Save(0));
  const auto next_errors = Rollback::StopStorageTracking(m_system, m_ring.Reset(m_system, 0));
  EXPECT_TRUE(next_errors[StorageId::WiiNand]);

  HostFileSystem fresh_nand(ProfilePath() + "/fresh-nand");
  EXPECT_FALSE(fresh_nand.HasRollbackRestoreFailure());
}

TEST_F(StorageRollbackTest, ShutdownRestoresDirectoryWithoutReopeningFile)
{
  ASSERT_EQ(m_fs->CreateDirectory(0, 0, "/tmp/prior", 0, MODES), ResultCode::Success);
  ASSERT_TRUE(Save(0));
  ASSERT_EQ(m_fs->Delete(0, 0, "/tmp/prior"), ResultCode::Success);
  ASSERT_EQ(m_fs->CreateFile(0, 0, "/tmp/prior", 0, MODES), ResultCode::Success);
  auto file = m_fs->OpenFile(0, 0, "/tmp/prior", Mode::ReadWrite);
  ASSERT_TRUE(file);
  ResetRing(0);
  const auto meta = m_fs->GetMetadata(0, 0, "/tmp/prior");
  ASSERT_TRUE(meta);
  EXPECT_FALSE(meta->is_file);
  EXPECT_FALSE(file->GetStatus());
  EXPECT_EQ(m_fs->Close(file->Release()), ResultCode::Success);
}

TEST_F(StorageRollbackTest, RewindsOldestRetainedSnapshotAndDiscardsFuture)
{
  ASSERT_TRUE(Save(0));
  ASSERT_EQ(m_fs->CreateFile(0, 0, "/tmp/kept", 0, MODES), ResultCode::Success);
  const auto first = Save(1);
  ASSERT_TRUE(first);
  ASSERT_EQ(m_fs->Rename(0, 0, "/tmp/kept", "/sys/kept"), ResultCode::Success);
  ASSERT_TRUE(Save(2));
  EXPECT_FALSE(m_ring.Has(0));
  ASSERT_EQ(m_fs->Delete(0, 0, "/sys/kept"), ResultCode::Success);

  ASSERT_TRUE(Load(1));
  EXPECT_FALSE(m_ring.Has(2));
  EXPECT_EQ(Rollback::GetStorageMarks(Rollback::GetStorageParticipants(m_system)), *first);
  EXPECT_TRUE(m_fs->GetMetadata(0, 0, "/tmp/kept").has_value());
  EXPECT_FALSE(m_fs->GetMetadata(0, 0, "/sys/kept").has_value());
}

TEST_F(StorageRollbackTest, ReplayingRenameReproducesMarks)
{
  ASSERT_EQ(m_fs->CreateFile(0, 0, "/tmp/kept", 0, MODES), ResultCode::Success);
  const auto first = Save(1);
  ASSERT_TRUE(first);
  ASSERT_TRUE((*first)[StorageId::WiiNand]);
  ASSERT_EQ(m_fs->Rename(0, 0, "/tmp/kept", "/sys/kept"), ResultCode::Success);
  const auto second = Save(2);
  ASSERT_TRUE(second);
  EXPECT_GT((*second)[StorageId::WiiNand], (*first)[StorageId::WiiNand]);

  ASSERT_TRUE(Load(1));
  EXPECT_EQ(Save(1), first);
  ASSERT_EQ(m_fs->Rename(0, 0, "/tmp/kept", "/sys/kept"), ResultCode::Success);
  EXPECT_EQ(Save(2), second);
  ASSERT_TRUE(Load(1));
  EXPECT_TRUE(m_fs->GetMetadata(0, 0, "/tmp/kept").has_value());
}

}  // namespace
