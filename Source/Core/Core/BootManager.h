// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <expected>
#include <memory>
#include <string>

namespace Core
{
class System;
}
struct BootParameters;
struct WindowSystemInfo;

namespace BootManager
{
std::expected<void, std::string> BootCore(Core::System& system, std::unique_ptr<BootParameters> parameters,
                                          const WindowSystemInfo& wsi);

// Synchronise Dolphin's configuration with the SYSCONF (which may have changed during emulation),
// and restore settings that were overridden by per-game INIs or for some other reason.
void RestoreConfig();
}  // namespace BootManager
