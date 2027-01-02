// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Common/CommonTypes.h"

class PointerWrap;

namespace Core
{
class CPUThreadGuard;
}

namespace Gecko
{
class GeckoCode
{
public:
  GeckoCode() = default;
  struct Code
  {
    u32 address = 0;
    u32 data = 0;
    std::string original_line;
  };

  std::vector<Code> codes;
  std::string name, creator;
  std::vector<std::string> notes;

  bool enabled = false;
  bool default_enabled = false;
  bool user_defined = false;
};

bool operator==(const GeckoCode& lhs, const GeckoCode& rhs);

bool operator==(const GeckoCode::Code& lhs, const GeckoCode::Code& rhs);

// Installation address for codehandler.bin in the Game's RAM
constexpr u32 INSTALLER_BASE_ADDRESS = 0x80001800;
constexpr u32 INSTALLER_END_ADDRESS = 0x80003000;
constexpr u32 ENTRY_POINT = INSTALLER_BASE_ADDRESS + 0xA8;
// If the GCT is max-length then this is the second word of the End code (0xF0000000 0x00000000)
// If the table is shorter than the max-length then this address is unused / contains trash.
constexpr u32 HLE_TRAMPOLINE_ADDRESS = INSTALLER_END_ADDRESS - 4;

// This forms part of a communication protocol with HLE_Misc::GeckoCodeHandlerICacheFlush.
// Basically, codehandleronly.s doesn't use ICBI like it's supposed to when patching the
// game's code. This results in the JIT happily ignoring all code patches for blocks that
// are already compiled. The hack for getting around that is that the first 5 frames after
// the handler is installed (0xD01F1BAD -> +5 -> 0xD01F1BB2) cause full ICache resets.
//
// GeckoCodeHandlerICacheFlush will increment this value 5 times then cease flushing the ICache to
// preserve the emulation performance.
constexpr u32 MAGIC_GAMEID = 0xD01F1BAD;

// What a code does to memory, worked out without the code handler.
struct CodePatches
{
  struct Write
  {
    u32 address = 0;
    u32 value = 0;
    u32 size = 4;  // 1, 2 or 4 bytes

    bool operator==(const Write&) const = default;
  };

  std::vector<Write> writes;
  // The instructions our hooks jump to. They live in the code list, so they have to still be there
  // before we can apply the writes.
  std::vector<Write> hook_code;
};

// Returns nothing if the code uses a type we can't apply ourselves. list_address is where the code's
// first line is in the code list.
std::optional<CodePatches> GetCodePatches(const GeckoCode& code, u32 list_address);

// The host only sends the lines of its codes, not where each code starts and ends. If they're the
// same lines as own_codes, this splits them up the same way, so that a code we can't apply gets
// skipped on its own like it does for the host. Otherwise they all go into one code.
std::vector<GeckoCode> GroupSyncedLines(std::span<const std::pair<u32, u32>> lines,
                                        std::span<const GeckoCode> own_codes);

size_t CountEnabledCodes();
void SetActiveCodes(std::span<const GeckoCode> gcodes, const std::string& game_id, u16 revision);
void SetSyncedCodesAsActive();
void UpdateSyncedCodes(std::span<const GeckoCode> gcodes);
std::vector<GeckoCode> SetAndReturnActiveCodes(std::span<const GeckoCode> gcodes);
void RunCodeHandler(const Core::CPUThreadGuard& guard);
// Brawl mods replace our code handler with their own when they boot, and theirs only knows about the
// mod's codes. Once that happens, we apply ours here every time the mod's handler finishes.
void ApplyCodesAfterModHandler(const Core::CPUThreadGuard& guard);
void Shutdown();
void DoState(PointerWrap&);

}  // namespace Gecko
