// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "InputCommon/ControllerInterface/CoreDevice.h"

class InputConfig;
enum class PadGroup;
struct GCPadStatus;

namespace ControllerEmu
{
class ControlGroup;
}

namespace Pad
{
void Shutdown();
void Initialize();
void LoadConfig();
void GenerateDynamicInputTextures();
bool IsInitialized();

InputConfig* GetConfig();

GCPadStatus GetStatus(int pad_num);

// When to hold Z on port 1 while a native replay boots, in frames since boot. A is pressed for one
// frame as Z is let go, which starts the replay. Mods take different times to get to the replay
// menu, so the launch ticket can set these.
struct ReplayBootTiming
{
  static constexpr u64 MAX_FRAME = 60 * 60 * 5;

  u64 z_press_frame = 0;
  u64 z_release_frame = 60 * 12;
};

void StartReplayBootInput(const ReplayBootTiming& timing);
void StopReplayBootInput();
bool IsReplayBootInputActive(int pad_num);
void ApplyReplayBootInput(int pad_num, GCPadStatus* status);
ControllerEmu::ControlGroup* GetGroup(int pad_num, PadGroup group);
void Rumble(int pad_num, ControlState strength);
void ResetRumble(int pad_num);

bool GetMicButton(int pad_num);
}  // namespace Pad
