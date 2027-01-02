// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "Common/CommonTypes.h"
#include "Common/EnumMap.h"

class PointerWrap;

namespace Core
{
class System;
}

namespace Rollback
{
// Stable identities for independently rewindable storage. A machine can have multiple
// participants, including both GameCube card slots.
enum class StorageId : std::size_t
{
  WiiNand,
  GCNMemCardA,
  GCNMemCardB,
};

constexpr std::array STORAGE_IDS{
  StorageId::WiiNand,
  StorageId::GCNMemCardA,
  StorageId::GCNMemCardB,
  // TODO: add support for other EXI devices that may require rollback.
  // To my knowledge, this will probably only be the Triforce baseboard
  // which supports Mario Kart Arcade GP DX and F-Zero AX.
  //
  // StorageId::TriforceBaseboard,
};

class StorageRollback
{
public:
  virtual ~StorageRollback() = default;

  // The device serializes its journal position inside DoState, before reopening dependent
  // handles on load. Measuring, retrying a save, or immediately reserializing a restored
  // snapshot must not advance the mark. Replaying the same changes must yield the same marks.
  virtual void DoRollbackStorageState(PointerWrap& p) = 0;

  // Position of the most recent save or restore. Marks are local to this participant and
  // nondecreasing on a forward timeline. A rewind discards the abandoned future.
  virtual u64 LastRollbackMark() const = 0;

  // Keep the oldest retained mark and everything needed to restore it. Zero is a valid
  // initial position and keeps all history, including for a newly loaded keyframe.
  virtual void TrimRollbackHistory(u64 oldest_mark) = 0;

  // On session stop, undo writes after the confirmed mark before allowing disk flushes.
  // A standalone snapshot capture has no unconfirmed writes, so keep the current state.
  virtual void StopRollbackTracking(std::optional<u64> confirmed_mark = std::nullopt) = 0;

  // Reporting an error during a load must never make a failed restore safe to persist.
  bool TakeRollbackError() { return std::exchange(m_rollback_error, false); }
  bool HasRollbackRestoreFailure() const { return m_rollback_restore_failed; }

protected:
  void RecordRollbackError() { m_rollback_error = true; }
  void RecordRestoreFailure()
  {
    RecordRollbackError();
    m_rollback_restore_failed = true;
  }

private:
  bool m_rollback_error = false;
  bool m_rollback_restore_failed = false;
};

using StorageParticipants = Common::EnumMap<StorageRollback*, STORAGE_IDS.back()>;
// An absent participant has no mark, even when another participant is at position zero.
using StorageMarks = Common::EnumMap<std::optional<u64>, STORAGE_IDS.back()>;
using StorageRestoreErrors = Common::EnumMap<bool, STORAGE_IDS.back()>;

bool HasWiiNandRestoreFailure(Core::System& system);

// Borrowed pointers, valid while the current devices remain installed. Do not retain across
// DoState or device changes.
StorageParticipants GetStorageParticipants(Core::System& system);
// Apply saved marks after guest execution ends. Empty marks keep the live storage state.
StorageRestoreErrors StopStorageTracking(Core::System& system, const StorageMarks& confirmed_marks);
StorageMarks GetStorageMarks(const StorageParticipants& participants);
std::string_view StorageName(StorageId id);
std::string FormatStorageMarks(const StorageMarks& marks);
}  // namespace Rollback
