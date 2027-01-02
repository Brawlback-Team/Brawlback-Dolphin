// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Rollback/StorageRollback.h"

#include <fmt/format.h>

#include "Common/Logging/Log.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"
#include "Core/IOS/FS/HostBackend/FS.h"
#include "Core/IOS/IOS.h"
#include "Core/System.h"

namespace Rollback
{
namespace
{
StorageRollback* GetWiiNand(Core::System& system)
{
  auto* ios = system.GetIOS();
  if (!ios)
    return nullptr;

  return static_cast<IOS::HLE::FS::HostFileSystem*>(ios->GetFS().get());
}

StorageRollback* GetGCNMemCard(Core::System& system, ExpansionInterface::Slot slot)
{
  using ExpansionInterface::EXIDeviceType;

  auto& exi = system.GetExpansionInterface();
  if (!exi.GetChannel(ExpansionInterface::SlotToEXIChannel(slot)))
    return nullptr;

  auto* device = exi.GetDevice(slot);
  if (!device || (device->m_device_type != EXIDeviceType::MemoryCard &&
                  device->m_device_type != EXIDeviceType::MemoryCardFolder))
    return nullptr;

  return static_cast<ExpansionInterface::CEXIMemoryCard*>(device);
}
}  // namespace

bool HasWiiNandRestoreFailure(Core::System& system)
{
  const auto* nand = GetWiiNand(system);
  return nand && nand->HasRollbackRestoreFailure();
}

StorageParticipants GetStorageParticipants(Core::System& system)
{
  using ExpansionInterface::Slot;

  StorageParticipants participants{};
  participants[StorageId::WiiNand] = GetWiiNand(system);
  participants[StorageId::GCNMemCardA] = GetGCNMemCard(system, Slot::A);
  participants[StorageId::GCNMemCardB] = GetGCNMemCard(system, Slot::B);
  return participants;
}

StorageRestoreErrors StopStorageTracking(Core::System& system, const StorageMarks& confirmed_marks)
{
  StorageRestoreErrors errors{};
  const auto participants = GetStorageParticipants(system);

  for (StorageId id : STORAGE_IDS)
  {
    if (auto* storage = participants[id])
    {
      storage->StopRollbackTracking(confirmed_marks[id]);
      errors[id] = storage->TakeRollbackError() || storage->HasRollbackRestoreFailure();
      if (errors[id])
        ERROR_LOG_FMT(CORE, "Rollback: failed to restore {} on session stop", StorageName(id));
    }
  }
  return errors;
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
