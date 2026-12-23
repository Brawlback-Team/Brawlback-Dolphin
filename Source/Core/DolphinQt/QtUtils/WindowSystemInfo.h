// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/WindowSystemInfo.h"

class QWindow;

namespace QtUtils
{
WindowSystemType GetWindowSystemType();
WindowSystemInfo GetWindowSystemInfo(QWindow* window);
}  // namespace QtUtils
