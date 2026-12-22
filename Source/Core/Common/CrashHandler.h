// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

namespace Common::CrashHandler
{
// Catches the ways Dolphin dies: an uncaught C++ exception, a crash and abort(). Each one writes
// what it knows to the log, and on Windows a minidump, and then lets the process end the way it
// would have, so its exit code still says what happened. Call it first thing in main().
void Install();

// Where crash lines and dumps go once the user folder is known. Until then they only go to stderr.
// Dumps are named dolphin-crash-<pid>.dmp, so whoever started Dolphin can find its own.
void SetLogPaths(const std::string& log_file, const std::string& dump_directory);
}  // namespace Common::CrashHandler
