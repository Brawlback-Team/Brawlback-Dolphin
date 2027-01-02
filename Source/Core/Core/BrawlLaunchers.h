// Copyright 2026 Brawlback Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// Names of the vanilla Brawl launchers bundled in the Dolphin user folder's Launcher directory.
// The Brawlback client's Brawl GameConfig names the same files, so keep the two in sync.
namespace BrawlLaunchers
{
constexpr char NETPLAY_FILE_NAME[] = "Brawl Netplay Launcher.dol";

// Dolphin derives a launcher's game ID from its file name.
constexpr char NETPLAY_GAME_ID[] = "ID-Brawl Netplay Launcher";
}  // namespace BrawlLaunchers
