// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "Common/Event.h"
#include "Core/HW/GCMemcard/GCIFile.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardBase.h"
#include "DiscIO/Enums.h"

// Uncomment this to write the system data of the memorycard from directory to disc
// #define _WRITE_MC_HEADER 1
void MigrateFromMemcardFile(const std::string& directory_name, ExpansionInterface::Slot card_slot,
                            DiscIO::Region region);

class GCMemcardDirectory : public MemoryCardBase
{
public:
  GCMemcardDirectory(std::string directory, ExpansionInterface::Slot slot,
                     const Memcard::HeaderData& header_data, u32 game_id);
  ~GCMemcardDirectory() override;

  GCMemcardDirectory(const GCMemcardDirectory&) = delete;
  GCMemcardDirectory& operator=(const GCMemcardDirectory&) = delete;
  GCMemcardDirectory(GCMemcardDirectory&&) = delete;
  GCMemcardDirectory& operator=(GCMemcardDirectory&&) = delete;

  static std::vector<std::string> GetFileNamesForGameID(const std::string& directory,
                                                        const std::string& game_id);
  void FlushToFile();
  void FlushThread();
  s32 Read(u32 src_address, s32 length, u8* dest_address) override;
  s32 Write(u32 dest_address, s32 length, const u8* src_address) override;
  void ClearBlock(u32 address) override;
  void ClearAll() override {}
  void DoState(PointerWrap& p) override;
  void SetRollbackTracking(bool active) override;

  // One interval between snapshots. Data blocks are indexed within a save because a
  // directory update can remap a physical block to a different file.
  struct Undo
  {
    struct Save
    {
      Memcard::DEntry header;
      std::string filename;
      std::vector<u16> used_blocks;
      bool dirty;
      bool loaded;
      std::map<size_t, Memcard::GCMBlock> blocks;
      std::optional<std::vector<Memcard::GCMBlock>> discarded;
    };
    size_t save_count;
    size_t pending_deletion_count;
    std::map<u32, Memcard::GCMBlock> system_blocks;
    std::map<size_t, Save> saves;
  };
  void BeginInterval(Undo& undo);
  void EndInterval() { m_undo = nullptr; }
  void RestoreInterval(Undo& undo);

private:
  void RecordSave(size_t index, bool discard, int data_block = -1);
  Undo* m_undo = nullptr;
  bool LoadGCI(Memcard::GCIFile gci);
  std::span<u8> GetSystemBlock(u32 block);
  // Returns a full block or an empty span if the block is unavailable.
  std::span<u8> GetBlock(u32 block, bool writing);
  inline void SyncSaves();
  bool SetUsedBlocks(int save_index);

  u32 m_game_id;
  s32 m_last_block;
  std::span<u8> m_last_block_data;

  Memcard::Header m_hdr;
  Memcard::Directory m_dir1;
  Memcard::Directory m_dir2;
  Memcard::BlockAlloc m_bat1;
  Memcard::BlockAlloc m_bat2;
  std::vector<Memcard::GCIFile> m_saves;
  struct PendingDeletion
  {
    std::string filename;
    Memcard::DEntry header;
  };
  std::vector<PendingDeletion> m_pending_deletions;

  std::string m_save_directory;
  Common::Event m_flush_trigger;
  std::mutex m_write_mutex;
  bool m_rollback_tracking = false;
  Common::Flag m_exiting;
  std::thread m_flush_thread;
};
