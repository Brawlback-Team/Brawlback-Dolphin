// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <limits>
#include <optional>
#include <string>

#include <gtest/gtest.h>

#include "AudioCommon/AudioCommon.h"
#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/WindowSystemInfo.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/DSPEmulator.h"
#include "Core/HW/DSP.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/HW.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/FS/HostBackend/FS.h"
#include "Core/IOS/IOS.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/Rollback/Rollback.h"
#include "Core/Rollback/StorageRollback.h"
#include "Core/System.h"
#include "Core/WiiRoot.h"
#include "DiscIO/Enums.h"
#include "UICommon/UICommon.h"
#include "VideoCommon/VideoBackendBase.h"

namespace
{
using namespace IOS::HLE::FS;

// Exercise device discovery and the real snapshot ring without a disc or render window.
class StorageRollbackTestBase : public testing::Test
{
protected:
  void SetUp() override
  {
    ASSERT_FALSE(m_profile.empty());
    UICommon::SetUserDirectory(m_profile);
    UICommon::Init();
    Config::SetCurrent(Config::MAIN_CPU_THREAD, false);
    Config::SetCurrent(Config::MAIN_CPU_CORE, PowerPC::CPUCore::Interpreter);
    Config::SetCurrent(Config::MAIN_DSP_HLE, true);
    Config::SetCurrent(Config::MAIN_AUDIO_BACKEND, std::string(BACKEND_NULLSOUND));
    Config::SetCurrent(Config::MAIN_GFX_BACKEND, std::string("Null"));
    SConfig::GetInstance().m_region = DiscIO::Region::Unknown;
    ConfigureDevices();
    m_system.SetIsWii(IsWii());
    m_system.Initialize();
    Core::DeclareAsCPUThread();
    Core::InitializeWiiRoot(false);
    AudioCommon::InitSoundStream(m_system);
    HW::Init(m_system, nullptr);
    const WindowSystemInfo wsi;
    VideoBackendBase::PopulateBackendInfo(wsi);
    m_video_initialized = g_video_backend->Initialize(wsi);
    ASSERT_TRUE(m_video_initialized);
    ASSERT_TRUE(m_system.GetDSP().GetDSPEmulator()->Initialize(true, false));
    if (m_system.GetIOS())
      m_fs = m_system.GetIOS()->GetFS().get();
  }

  void TearDown() override
  {
    if (m_profile.empty())
      return;

    // Treat every completed snapshot as confirmed during cleanup.
    ResetRing(std::numeric_limits<s64>::max());
    if (m_video_initialized)
      g_video_backend->Shutdown();
    HW::Shutdown(m_system);
    AudioCommon::ShutdownSoundStream(m_system);
    Core::ShutdownWiiRoot();
    Core::UndeclareAsCPUThread();
    m_system.SetIsWii(m_was_wii);
    UICommon::Shutdown();
    File::DeleteDirRecursively(m_profile);
  }

  void ResetRing(s64 frame)
  {
    Rollback::StopStorageTracking(m_system, m_ring.Reset(m_system, frame));
  }

  auto Save(s64 frame)
  {
    m_ring.Save(m_system, frame);
    return m_ring.StorageMarksForFrame(frame);
  }

  bool Load(s64 frame) { return m_ring.Load(m_system, frame); }

  virtual void ConfigureDevices() {}
  virtual bool IsWii() const { return true; }
  const std::string& ProfilePath() const { return m_profile; }
  Core::System& m_system = Core::System::GetInstance();
  Rollback::SnapshotRing m_ring{2};
  FileSystem* m_fs = nullptr;

private:
  const std::string m_profile = File::CreateTempDir();
  const bool m_was_wii = m_system.IsWii();
  bool m_video_initialized = false;
};

}  // namespace
