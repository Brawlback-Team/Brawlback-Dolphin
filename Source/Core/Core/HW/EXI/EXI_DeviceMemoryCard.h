// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardDirectory.h"
#include "Core/Rollback/StorageRollback.h"

class MemoryCardBase;
class PointerWrap;

namespace Core
{
class System;
}
namespace CoreTiming
{
class CoreTimingManager;
}
namespace Movie
{
class MovieManager;
}

namespace ExpansionInterface
{
enum class Slot : int;

enum class AllowMovieFolder
{
  Yes,
  No,
};

class CEXIMemoryCard : public IEXIDevice, public Rollback::StorageRollback
{
public:
  CEXIMemoryCard(Core::System& system, Slot slot, bool gci_folder,
                 const Memcard::HeaderData& header_data);
  ~CEXIMemoryCard() override;
  void SetCS(int cs) override;
  bool IsInterruptSet() override;
  bool UseDelayedTransferCompletion() const override;
  bool IsPresent() const override;
  void DoState(PointerWrap& p) override;
  void DMARead(u32 addr, u32 size) override;
  void DMAWrite(u32 addr, u32 size) override;
  void DoRollbackStorageState(PointerWrap& p) override;
  u64 LastRollbackMark() const override { return m_rollback_mark; }
  void TrimRollbackHistory(u64 oldest_mark) override;
  void StopRollbackTracking() override { StopRollbackTracking(std::nullopt); }
  void StopRollbackTracking(std::optional<u64> confirmed_mark);
  bool TakeRollbackError() override { return std::exchange(m_rollback_error, false); }

  // CoreTiming events need to be registered during boot since CoreTiming is DoState()-ed
  // before ExpansionInterface so we'll lose the save stated events if the callbacks are
  // not already registered first.
  static void Init(CoreTiming::CoreTimingManager& core_timing);
  static void Shutdown();

  static std::pair<std::string /* path */, bool /* migrate */>
  GetGCIFolderPath(Slot card_slot, AllowMovieFolder allow_movie_folder, Movie::MovieManager& movie);

private:
  void DoCommandState(PointerWrap& p);
  void RewindJournal(u64 mark);
  void JournalBeforeWrite(u32 address, u32 size);
  struct JournalEntry
  {
    u64 sequence;
    u32 address;
    std::vector<u8> contents;
    std::unique_ptr<GCMemcardDirectory::Undo> folder;
  };
  std::deque<JournalEntry> m_journal;
  std::set<u32> m_journal_blocks;
  u64 m_journal_next = 0;
  u64 m_journal_floor = 0;
  u64 m_rollback_mark = 0;
  bool m_rollback_tracking = false;
  bool m_rollback_error = false;
  GCMemcardDirectory* m_folder = nullptr;

  void AdvanceAddress(u32 bytes);
  void SetupGciFolder(const Memcard::HeaderData& header_data);
  void SetupRawMemcard(u16 size_mb);
  static void EventCompleteFindInstance(Core::System& system, u64 userdata,
                                        const std::function<void(CEXIMemoryCard*)>& callback);

  // Scheduled when a command that required delayed end signaling is done.
  static void CmdDoneCallback(Core::System& system, u64 userdata, s64 cyclesLate);

  // Scheduled when memory card is done transferring data
  static void TransferCompleteCallback(Core::System& system, u64 userdata, s64 cyclesLate);

  // Signals that the command that was previously executed is now done.
  void CmdDone();

  // Signals that the transfer that was previously executed is now done.
  void TransferComplete();

  // Variant of CmdDone which schedules an event later in the future to complete the command.
  void CmdDoneLater(u64 cycles);

  enum class Command
  {
    NintendoID = 0x00,
    ReadArray = 0x52,
    ArrayToBuffer = 0x53,
    SetInterrupt = 0x81,
    WriteBuffer = 0x82,
    ReadStatus = 0x83,
    ReadID = 0x85,
    ReadErrorBuffer = 0x86,
    WakeUp = 0x87,
    Sleep = 0x88,
    ClearStatus = 0x89,
    SectorErase = 0xF1,
    PageProgram = 0xF2,
    ExtraByteProgram = 0xF3,
    ChipErase = 0xF4,
  };

  Slot m_card_slot;
  //! memory card state

  // STATE_TO_SAVE
  int m_interrupt_switch;
  bool m_interrupt_set;
  Command m_command;
  int m_status;
  u32 m_position;
  std::array<u8, Memcard::PROGRAM_BUFFER_SIZE> m_programming_buffer;
  //! memory card parameters
  unsigned int m_card_id;
  unsigned int m_address = 0;
  u32 m_memory_card_size;
  std::unique_ptr<MemoryCardBase> m_memory_card;

protected:
  void TransferByte(u8& byte) override;
};
}  // namespace ExpansionInterface
