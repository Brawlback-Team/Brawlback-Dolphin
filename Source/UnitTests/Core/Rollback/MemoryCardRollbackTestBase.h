// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include <gtest/gtest.h>

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Channel.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

#include "../MemoryCardTestUtils.h"
#include "StorageRollbackTestBase.h"

namespace
{
using ExpansionInterface::Slot;

constexpr u32 SECOND_SAVE_BLOCK = MemoryCardTestUtils::SAVE_START + Memcard::BLOCK_SIZE;
constexpr u32 DMA_BUFFER = 0x1000;  // Scratch space in emulated RAM.

class StorageRollbackMemoryCardTest : public StorageRollbackTestBase
{
protected:
  void SetUp() override
  {
    ASSERT_NO_FATAL_FAILURE(StorageRollbackTestBase::SetUp());
    ASSERT_NE(Card(), nullptr);
    ASSERT_TRUE(Card()->IsPresent());
  }

  void ConfigureDevices() override
  {
    // Managed matches allow in-game writes but keep the original save read-only.
    Config::SetCurrent(Config::SESSION_SAVE_DATA_WRITABLE, false);
    // Use the smallest card (59 free blocks) for both slots.
    Config::SetCurrent(Config::MAIN_MEMORY_CARD_SIZE, 0);
    Config::SetCurrent(Config::MAIN_SLOT_A, ExpansionInterface::EXIDeviceType::MemoryCard);
    Config::SetCurrent(Config::MAIN_SLOT_B, ExpansionInterface::EXIDeviceType::MemoryCard);
    Config::SetCurrent(Config::MAIN_MEMCARD_A_PATH, m_raw_path);
    Config::SetCurrent(Config::MAIN_MEMCARD_A_PATH_OVERRIDE, m_raw_path);
    Config::SetCurrent(Config::MAIN_MEMCARD_B_PATH, ProfilePath() + "/card-b.raw");
  }

  ExpansionInterface::IEXIDevice* Card(Slot slot = Slot::A)
  {
    return m_system.GetExpansionInterface().GetDevice(slot);
  }

  void CheckReadOnlySave(const std::string& path)
  {
    using namespace ExpansionInterface;
    using namespace MemoryCardTestUtils;
    std::string original;
    ASSERT_TRUE(File::ReadFileToString(path, original));
    ASSERT_TRUE(Save(0));
    Program(Card(), {FIRST_BYTE});
    EXPECT_EQ(ReadByte(Card()), FIRST_BYTE);

    // Confirm the write so only the read-only setting prevents it from reaching disk.
    ASSERT_TRUE(Save(1));
    ResetRing(1);
    ASSERT_EQ(ReadByte(Card()), FIRST_BYTE);
    auto* channel = m_system.GetExpansionInterface().GetChannel(SlotToEXIChannel(Slot::A));
    channel->AddDevice(EXIDeviceType::None, SlotToEXIDevice(Slot::A));

    std::string persisted;
    ASSERT_TRUE(File::ReadFileToString(path, persisted));
    EXPECT_EQ(persisted, original);
  }

  const std::string m_raw_path = ProfilePath() + "/card-a.raw";
};

}  // namespace
