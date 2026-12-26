// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "DiscIO/RiivolutionPatcher.h"

class BootSessionData;

namespace IOS::HLE::FS
{
struct NandRedirect;
}

namespace Core
{
enum class RestoreReason
{
  EmulationEnd,
  CrashRecovery,
};

void InitializeWiiRoot(bool use_temporary, const BootSessionData* boot_session_data = nullptr);
void ShutdownWiiRoot();

bool WiiRootIsInitialized();
bool WiiRootIsTemporary();

void BackupWiiSettings();
void RestoreWiiSettings(RestoreReason reason);

// Initialize or clean up the filesystem contents. If a save or replay couldn't be copied in, this
// returns a message for the user, and the game shouldn't be started.
std::expected<void, std::string> InitializeWiiFileSystemContents(
    std::optional<DiscIO::Riivolution::SavegameRedirect> save_redirect,
    const BootSessionData& boot_session_data);
void CleanUpWiiFileSystemContents(const BootSessionData& boot_session_data);

const std::vector<IOS::HLE::FS::NandRedirect>& GetActiveNandRedirects();
}  // namespace Core
