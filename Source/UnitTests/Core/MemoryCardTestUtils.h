// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <climits>
#include <initializer_list>
#include <span>

#include "Common/CommonTypes.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/GCMemcard/GCMemcard.h"

namespace MemoryCardTestUtils
{
using ExpansionInterface::IEXIDevice;

// The first free block follows the header, two directories and two allocation tables.
constexpr u32 SAVE_START = Memcard::SYSTEM_AREA_SIZE;
constexpr u8 ERASED = 0xff;
constexpr u8 FIRST_BYTE = 0x12;
constexpr u8 NEXT_BYTE = 0x34;
constexpr u8 EXTRA_BYTE = 0xab;

// Send the card's wire commands through EXI, including the two-byte sector number.
constexpr u8 READ_ARRAY = 0x52;
constexpr u8 ERASE_BLOCK = 0xf1;
constexpr u8 PAGE_PROGRAM = 0xf2;

// Single-byte EXI transfers use the high byte of the 32-bit register.
constexpr u32 EXI_BYTE_SHIFT = 24;

inline void SendByte(IEXIDevice* card, u8 byte)
{
  card->ImmWrite(static_cast<u32>(byte) << EXI_BYTE_SHIFT, 1);
}

inline void SendBytes(IEXIDevice* card, std::span<const u8> bytes)
{
  for (u8 byte : bytes)
    SendByte(card, byte);
}

inline void SendBytes(IEXIDevice* card, std::initializer_list<u8> bytes)
{
  SendBytes(card, std::span{bytes});
}

inline void Begin(IEXIDevice* card, u8 command, u32 address)
{
  card->SetCS(1);
  const u32 sector = address / Memcard::SECTOR_SIZE;
  const u8 sector_high = static_cast<u8>(sector >> CHAR_BIT);
  const u8 sector_low = static_cast<u8>(sector);
  SendBytes(card, {command, sector_high, sector_low});
  if (command != ERASE_BLOCK)
  {
    // The remaining bytes select a page within the sector and a byte within the page.
    const u32 offset = address % Memcard::SECTOR_SIZE;
    const u8 page = static_cast<u8>(offset / Memcard::PROGRAM_BUFFER_SIZE);
    const u8 byte = static_cast<u8>(offset % Memcard::PROGRAM_BUFFER_SIZE);
    SendBytes(card, {page, byte});
  }
}

inline void Program(IEXIDevice* card, std::span<const u8> bytes, u32 address = SAVE_START)
{
  Begin(card, PAGE_PROGRAM, address);
  SendBytes(card, bytes);
  card->SetCS(0);
}

inline void Program(IEXIDevice* card, std::initializer_list<u8> bytes, u32 address = SAVE_START)
{
  Program(card, std::span{bytes}, address);
}

inline void EraseBlock(IEXIDevice* card, u32 address = SAVE_START)
{
  Begin(card, ERASE_BLOCK, address);
  card->SetCS(0);
}

inline u8 ReadByte(IEXIDevice* card, u32 address = SAVE_START)
{
  Begin(card, READ_ARRAY, address);
  card->ImmRead(4);  // Four dummy bytes precede the requested data.
  const u8 value = static_cast<u8>(card->ImmRead(1) >> EXI_BYTE_SHIFT);
  card->SetCS(0);
  return value;
}
}  // namespace MemoryCardTestUtils
