// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/GCMemcard/GCMemcardDirectory.h"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <utility>

void GCMemcardDirectory::BeginInterval(Undo& undo)
{
  undo.save_count = m_saves.size();
  undo.pending_deletion_count = m_pending_deletions.size();
  m_undo = &undo;
}

void GCMemcardDirectory::RecordSave(size_t index, bool discard, int data_block)
{
  // Newly created saves disappear when the original directory length is restored.
  if (!m_undo || index >= m_undo->save_count)
    return;
  auto& save = m_saves[index];
  auto [it, inserted] = m_undo->saves.try_emplace(index);
  auto& original = it->second;
  if (inserted)
  {
    original.header = save.m_gci_header;
    original.filename = save.m_filename;
    original.used_blocks = save.m_used_blocks;
    original.dirty = save.m_dirty;
    original.loaded = !save.m_save_data.empty();
  }
  if (original.discarded || !original.loaded)
    return;
  // A move or deletion clears the whole vector. Keep its allocation and patch any
  // blocks already overwritten in this interval when rewinding.
  if (discard)
    original.discarded.emplace(std::move(save.m_save_data));
  else if (data_block >= 0 && static_cast<size_t>(data_block) < save.m_save_data.size())
    original.blocks.try_emplace(data_block, save.m_save_data[data_block]);
}

void GCMemcardDirectory::RestoreInterval(Undo& undo)
{
  std::lock_guard lock(m_write_mutex);
  EndInterval();
  m_last_block = -1;
  m_last_block_data = {};
  for (const auto& [block, original] : undo.system_blocks)
    std::ranges::copy(original.m_block, GetSystemBlock(block).begin());
  m_saves.resize(undo.save_count);
  m_pending_deletions.resize(undo.pending_deletion_count);
  for (auto& [index, original] : undo.saves)
  {
    auto& save = m_saves[index];
    save.m_gci_header = original.header;
    save.m_filename = std::move(original.filename);
    save.m_used_blocks = std::move(original.used_blocks);
    save.m_dirty = original.dirty;
    if (!original.loaded)
      save.m_save_data.clear();
    else if (original.discarded)
      save.m_save_data = std::move(*original.discarded);
    for (const auto& [block, contents] : original.blocks)
      save.m_save_data[block] = contents;
  }
}

void GCMemcardDirectory::SetRollbackTracking(bool active)
{
  std::unique_lock lock(m_write_mutex);
  m_rollback_tracking = active;
  if (!active)
    m_flush_trigger.Set();
}
