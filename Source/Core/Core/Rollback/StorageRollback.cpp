// Copyright 2026 YouGame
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
    size_t nand_index = static_cast<std::size_t>(StorageId::WiiNand);
    participants[nand_index] = static_cast<IOS::HLE::FS::HostFileSystem*>(ios->GetFS().get());
  }
  return participants;
}

StorageMarks GetStorageMarks(const StorageParticipants& participants)
{
  StorageMarks marks{};
  for (std::size_t i = 0; i < participants.size(); ++i)
  {
    if (participants[i])
      marks[i] = participants[i]->LastRollbackMark();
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
  for (std::size_t i = 0; i < marks.size(); ++i)
  {
    if (marks[i])
    {
      if (!result.empty())
        result += ", ";
      result += fmt::format("{}={}", StorageName(static_cast<StorageId>(i)), *marks[i]);
    }
  }
  return result.empty() ? "none" : result;
}
}  // namespace Rollback
