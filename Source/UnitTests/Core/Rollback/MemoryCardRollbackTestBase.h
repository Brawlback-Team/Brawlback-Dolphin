// Copyright 2026 YouGame
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <gtest/gtest.h>

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Core/Config/MainSettings.h"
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
    ASSERT_NE(Card(Slot::B), nullptr);
  }

  void ConfigureDevices() override
  {
    // Use the smallest card (59 free blocks) for both slots.
    Config::SetCurrent(Config::MAIN_MEMORY_CARD_SIZE, 0);
    Config::SetCurrent(Config::MAIN_SLOT_A, ExpansionInterface::EXIDeviceType::MemoryCard);
    Config::SetCurrent(Config::MAIN_SLOT_B, ExpansionInterface::EXIDeviceType::MemoryCard);
    Config::SetCurrent(Config::MAIN_MEMCARD_A_PATH, ProfilePath() + "/card-a.raw");
    Config::SetCurrent(Config::MAIN_MEMCARD_A_PATH_OVERRIDE, ProfilePath() + "/card-a.raw");
    Config::SetCurrent(Config::MAIN_MEMCARD_B_PATH, ProfilePath() + "/card-b.raw");
  }

  ExpansionInterface::IEXIDevice* Card(Slot slot = Slot::A)
  {
    return m_system.GetExpansionInterface().GetDevice(slot);
  }

  void CheckCardRemoval()
  {
    using namespace ExpansionInterface;
    using namespace MemoryCardTestUtils;
    auto* channel = m_system.GetExpansionInterface().GetChannel(SlotToEXIChannel(Slot::A));
    const int index = SlotToEXIDevice(Slot::A);
    auto* card = Card();
    const auto type = card->m_device_type;
    ASSERT_TRUE(Save(0));
    Program(card, {FIRST_BYTE});
    ASSERT_TRUE(Save(1));
    ASSERT_TRUE(Save(2));  // No retained snapshot can undo FIRST_BYTE.
    Program(card, {NEXT_BYTE});

    EXPECT_EQ(ReadByte(card), NEXT_BYTE);

    // Force teardown without resetting the ring first, then reopen the backing store.
    channel->AddDevice(EXIDeviceType::None, index);
    channel->AddDevice(type, index);
    ASSERT_NE(Card(), nullptr);
    EXPECT_EQ(ReadByte(Card()), FIRST_BYTE);
  }
};

}  // namespace
