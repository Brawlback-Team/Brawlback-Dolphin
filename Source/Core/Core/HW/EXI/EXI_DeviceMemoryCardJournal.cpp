// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "Common/ChunkFile.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardBase.h"
#include "Core/HW/GCMemcard/GCMemcardDirectory.h"

namespace ExpansionInterface
{
void CEXIMemoryCard::JournalBeforeWrite(u32 address, u32 size)
{
  if (!m_rollback_tracking || size == 0)
    return;

  if (m_folder)
  {
    if (m_journal_next != m_rollback_mark)
      return;
    auto undo = std::make_unique<GCMemcardDirectory::Undo>();
    m_folder->BeginInterval(*undo);
    m_journal.push_back({m_journal_next++, 0, {}, std::move(undo)});
    return;
  }

  const u64 end = std::min<u64>(static_cast<u64>(address) + size, m_memory_card_size);
  // DMA can span several blocks. Capture each affected block only once.
  for (u64 block = address / Memcard::BLOCK_SIZE; block * Memcard::BLOCK_SIZE < end; ++block)
  {
    const u32 start = static_cast<u32>(block * Memcard::BLOCK_SIZE);
    if (!m_journal_blocks.insert(start).second)
      continue;
    std::vector<u8> contents(Memcard::BLOCK_SIZE);
    if (m_memory_card->Read(start, Memcard::BLOCK_SIZE, contents.data()) != Memcard::BLOCK_SIZE)
    {
      // The EXI write still proceeds, so the missing original block cannot be restored.
      RecordRestoreFailure();
      return;
    }
    m_journal.push_back({m_journal_next++, start, std::move(contents), nullptr});
  }
}

void CEXIMemoryCard::DoRollbackStorageState(PointerWrap& p)
{
  u64 mark = p.IsWriteMode() ? m_journal_next : m_rollback_mark;
  p.Do(mark);
  if (p.IsReadMode())
  {
    RewindJournal(mark);
    return;
  }
  if (!p.IsWriteMode())
  {
    return;
  }

  if (!m_rollback_tracking)
  {
    m_memory_card->SetRollbackTracking(true);
    m_journal_floor = mark;
    m_rollback_tracking = true;
  }
  if (m_folder)
    m_folder->EndInterval();
  m_rollback_mark = mark;
  m_journal_blocks.clear();
}

void CEXIMemoryCard::RewindJournal(u64 mark)
{
  if (!m_rollback_tracking || mark < m_journal_floor || mark > m_journal_next)
  {
    RecordRestoreFailure();
    return;
  }
  while (!m_journal.empty() && m_journal.back().sequence >= mark)
  {
    JournalEntry& entry = m_journal.back();
    if (m_folder)
    {
      m_folder->RestoreInterval(*entry.folder);
    }
    else if (m_memory_card->Write(entry.address, static_cast<s32>(entry.contents.size()),
                                  entry.contents.data()) != static_cast<s32>(entry.contents.size()))
    {
      RecordRestoreFailure();
    }
    m_journal.pop_back();
  }
  m_journal_next = mark;
  m_rollback_mark = mark;
  m_journal_blocks.clear();
}

void CEXIMemoryCard::TrimRollbackHistory(u64 oldest_mark)
{
  m_journal_floor = std::max(m_journal_floor, oldest_mark);
  while (!m_journal.empty() && m_journal.front().sequence < oldest_mark)
    m_journal.pop_front();
}

void CEXIMemoryCard::StopRollbackTracking(std::optional<u64> confirmed_mark)
{
  if (m_rollback_tracking && confirmed_mark && !HasRollbackRestoreFailure())
    RewindJournal(*confirmed_mark);
  if (m_folder)
    m_folder->EndInterval();
  // Always retire the journal so detach cannot retry at a different mark. Only a
  // successfully restored card may resume flushing to disk.
  if (m_rollback_tracking && !HasRollbackRestoreFailure())
    m_memory_card->SetRollbackTracking(false);
  m_rollback_tracking = false;
  m_journal.clear();
  m_journal_blocks.clear();
}
}  // namespace ExpansionInterface
