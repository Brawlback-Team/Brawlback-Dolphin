// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Rollback/StorageRollback.h"

#include <fmt/format.h>

#include "Core/IOS/FS/HostBackend/FS.h"
#include "Core/IOS/IOS.h"
#include "Core/System.h"

namespace Rollback
{
StorageParticipants GetStorageParticipants(Core::System& system)
{
  StorageParticipants participants{};
  if (IOS::HLE::EmulationKernel* ios = system.GetIOS())
  {
    participants[StorageId::WiiNand] =
        static_cast<IOS::HLE::FS::HostFileSystem*>(ios->GetFS().get());
  }
  return participants;
}

StorageMarks GetStorageMarks(const StorageParticipants& participants)
{
  StorageMarks marks{};
  for (StorageId id : STORAGE_IDS)
  {
    if (participants[id])
      marks[id] = participants[id]->LastRollbackMark();
  }
  return marks;
}

std::string_view StorageName(StorageId id)
{
  switch (id)
  {
  case StorageId::WiiNand:
    return "WiiNand";
  case StorageId::GCNMemCardA:
    return "GCNMemCardA";
  case StorageId::GCNMemCardB:
    return "GCNMemCardB";
  default:
    return "unknown";
  }
}

std::string FormatStorageMarks(const StorageMarks& marks)
{
  std::string result;
  for (StorageId id : STORAGE_IDS)
  {
    if (marks[id])
    {
      if (!result.empty())
        result += ", ";
      result += fmt::format("{}={}", StorageName(id), *marks[id]);
    }
  }
  return result.empty() ? "none" : result;
}
}  // namespace Rollback
