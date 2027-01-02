// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/GeckoCode.h"

#include <algorithm>
#include <iterator>
#include <mutex>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

#include "Common/ChunkFile.h"
#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"

#include "Core/AchievementManager.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/Host.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

#include <iostream>

namespace Gecko
{
static constexpr u32 CODE_SIZE = 8;

bool operator==(const GeckoCode& lhs, const GeckoCode& rhs)
{
  return lhs.codes == rhs.codes;
}

bool operator==(const GeckoCode::Code& lhs, const GeckoCode::Code& rhs)
{
  return std::tie(lhs.address, lhs.data) == std::tie(rhs.address, rhs.data);
}

enum class Installation
{
  Uninstalled,
  Installed,
  Failed
};

static Installation s_code_handler_installed = Installation::Uninstalled;
// the currently active codes
static std::vector<GeckoCode> s_active_codes;
static std::vector<GeckoCode> s_synced_codes;
static std::mutex s_active_codes_lock;
// Brawlback codes to run after regular mod codes
static std::set<std::string> s_logged_codes;

size_t CountEnabledCodes()
{
  if (!Config::AreCheatsEnabled())
    return 0;

  std::lock_guard guard(s_active_codes_lock);
  return s_active_codes.size();
}

void SetActiveCodes(std::span<const GeckoCode> gcodes, const std::string& game_id, u16 revision)
{
  std::lock_guard lk(s_active_codes_lock);

  s_active_codes.clear();
  if (Config::AreCheatsEnabled())
  {
    s_active_codes.reserve(gcodes.size());

    const auto should_be_activated = [&game_id, &revision](const GeckoCode& code) {
      return AchievementManager::GetInstance().ShouldGeckoCodeBeActivated(code, game_id, revision);
    };
    std::copy_if(gcodes.begin(), gcodes.end(), std::back_inserter(s_active_codes),
                 should_be_activated);
  }
  s_active_codes.shrink_to_fit();

  s_code_handler_installed = Installation::Uninstalled;
}

void SetSyncedCodesAsActive()
{
  s_active_codes.clear();
  s_active_codes.reserve(s_synced_codes.size());
  s_active_codes = s_synced_codes;
}

void UpdateSyncedCodes(std::span<const GeckoCode> gcodes)
{
  s_synced_codes.clear();
  s_synced_codes.reserve(gcodes.size());
  std::copy_if(gcodes.begin(), gcodes.end(), std::back_inserter(s_synced_codes),
               [](const GeckoCode& code) { return code.enabled; });
  s_synced_codes.shrink_to_fit();
}

std::vector<GeckoCode> GroupSyncedLines(std::span<const std::pair<u32, u32>> lines,
                                        std::span<const GeckoCode> own_codes)
{
  if (lines.empty())
    return {};

  std::vector<std::pair<u32, u32>> own_lines;
  for (const GeckoCode& code : own_codes)
  {
    for (const GeckoCode::Code& line : code.codes)
      own_lines.emplace_back(line.address, line.data);
  }

  std::vector<GeckoCode> codes;
  if (std::ranges::equal(lines, own_lines))
  {
    codes.assign(own_codes.begin(), own_codes.end());
  }
  else
  {
    GeckoCode& code = codes.emplace_back();
    code.name = "Synced Codes";
    for (const auto& [address, data] : lines)
      code.codes.push_back({address, data, {}});
  }

  for (GeckoCode& code : codes)
    code.enabled = true;
  return codes;
}

std::vector<GeckoCode> SetAndReturnActiveCodes(std::span<const GeckoCode> gcodes)
{
  std::lock_guard lk(s_active_codes_lock);

  s_active_codes.clear();
  if (Config::AreCheatsEnabled())
  {
    s_active_codes.reserve(gcodes.size());
    std::copy_if(gcodes.begin(), gcodes.end(), std::back_inserter(s_active_codes),
                 [](const GeckoCode& code) { return code.enabled; });
  }
  s_active_codes.shrink_to_fit();

  s_code_handler_installed = Installation::Uninstalled;

  return s_active_codes;
}

static u32 GetCodeListAddress(u64 code_handler_size)
{
  return INSTALLER_BASE_ADDRESS + static_cast<u32>(code_handler_size) - CODE_SIZE;
}

// The list has a header line before the codes and an end line after them.
static bool DoesCodeFit(const GeckoCode& code, u32 address)
{
  return address + code.codes.size() * CODE_SIZE <= INSTALLER_END_ADDRESS - CODE_SIZE;
}

// Requires s_active_codes_lock
// NOTE: Refer to "codehandleronly.s" from Gecko OS.
static Installation InstallCodeHandlerLocked(const Core::CPUThreadGuard& guard)
{
  std::string data;
  if (!File::ReadFileToString(File::GetSysDirectory() + GECKO_CODE_HANDLER, data))
  {
    ERROR_LOG_FMT(ACTIONREPLAY,
                  "Could not enable cheats because " GECKO_CODE_HANDLER " was missing.");
    return Installation::Failed;
  }

  if (data.size() > INSTALLER_END_ADDRESS - INSTALLER_BASE_ADDRESS - CODE_SIZE)
  {
    ERROR_LOG_FMT(ACTIONREPLAY, GECKO_CODE_HANDLER " is too big. The file may be corrupt.");
    return Installation::Failed;
  }

  u8 mmio_addr = 0xCC;
  if (guard.GetSystem().IsWii())
  {
    mmio_addr = 0xCD;
  }

  // Install code handler
  for (u32 i = 0; i < data.size(); ++i)
    PowerPC::MMU::HostWrite<u8>(guard, data[i], INSTALLER_BASE_ADDRESS + i);

  // Patch the code handler to the current system type (Gamecube/Wii)
  for (u32 h = 0; h < data.length(); h += 4)
  {
    // Patch MMIO address
    if (PowerPC::MMU::HostRead<u32>(guard, INSTALLER_BASE_ADDRESS + h) ==
        (0x3f000000u | ((mmio_addr ^ 1) << 8)))
    {
      NOTICE_LOG_FMT(ACTIONREPLAY, "Patching MMIO access at {:08x}", INSTALLER_BASE_ADDRESS + h);
      PowerPC::MMU::HostWrite<u32>(guard, 0x3f000000u | mmio_addr << 8, INSTALLER_BASE_ADDRESS + h);
    }
  }

  const u32 codelist_base_address = GetCodeListAddress(data.size());
  const u32 codelist_end_address = INSTALLER_END_ADDRESS;

  // Write a magic value to 'gameid' (codehandleronly does not actually read this).
  // This value will be read back and modified over time by HLE_Misc::GeckoCodeHandlerICacheFlush.
  PowerPC::MMU::HostWrite<u32>(guard, MAGIC_GAMEID, INSTALLER_BASE_ADDRESS);

  // Create GCT in memory
  PowerPC::MMU::HostWrite<u32>(guard, 0x00d0c0de, codelist_base_address);
  PowerPC::MMU::HostWrite<u32>(guard, 0x00d0c0de, codelist_base_address + 4);

  // Each code is 8 bytes (2 words) wide. There is a starter code and an end code.
  const u32 start_address = codelist_base_address + CODE_SIZE;
  const u32 end_address = codelist_end_address - CODE_SIZE;
  u32 next_address = start_address;

  // NOTE: Only active codes are in the list
  for (const GeckoCode& active_code : s_active_codes)
  {
    // If the code is not going to fit in the space we have left then we have to skip it
    if (!DoesCodeFit(active_code, next_address))
    {
      NOTICE_LOG_FMT(ACTIONREPLAY,
                     "Too many GeckoCodes! Ran out of storage space in Game RAM. Could "
                     "not write: \"{}\". Need {} bytes, only {} remain.",
                     active_code.name, active_code.codes.size() * CODE_SIZE,
                     end_address - next_address);
      continue;
    }

    for (const GeckoCode::Code& code : active_code.codes)
    {
      PowerPC::MMU::HostWrite<u32>(guard, code.address, next_address);
      PowerPC::MMU::HostWrite<u32>(guard, code.data, next_address + 4);
      next_address += CODE_SIZE;
    }
  }

  WARN_LOG_FMT(ACTIONREPLAY, "GeckoCodes: Using {} of {} bytes", next_address - start_address,
               end_address - start_address);

  // Stop code. Tells the handler that this is the end of the list.
  PowerPC::MMU::HostWrite<u32>(guard, 0xF0000000, next_address);
  PowerPC::MMU::HostWrite<u32>(guard, 0x00000000, next_address + 4);
  PowerPC::MMU::HostWrite<u32>(guard, 0, HLE_TRAMPOLINE_ADDRESS);

  s_logged_codes.clear();

  // Turn on codes
  PowerPC::MMU::HostWrite<u8>(guard, 1, INSTALLER_BASE_ADDRESS + 7);

  // Invalidate the icache and any asm codes
  auto& ppc_state = guard.GetSystem().GetPPCState();
  auto& memory = guard.GetSystem().GetMemory();
  auto& jit_interface = guard.GetSystem().GetJitInterface();
  for (u32 j = 0; j < (INSTALLER_END_ADDRESS - INSTALLER_BASE_ADDRESS); j += 32)
  {
    ppc_state.iCache.Invalidate(memory, jit_interface, INSTALLER_BASE_ADDRESS + j);
  }
  Host_JitCacheInvalidation();
  return Installation::Installed;
}

// Gecko needs to participate in the savestate system because the handler is embedded within the
// game directly. The PC may be inside the code handler in the save state and the codehandler.bin
// on the disk may be different resulting in the PC pointing at a different instruction and then
// the game malfunctions or crashes. [Also, self-modifying codes will break since the
// modifications will be reset]
void DoState(PointerWrap& p)
{
  std::lock_guard codes_lock(s_active_codes_lock);
  p.Do(s_code_handler_installed);
  // FIXME: The active codes list will disagree with the embedded GCT
}

void Shutdown()
{
  std::lock_guard codes_lock(s_active_codes_lock);
  s_active_codes.clear();
  s_code_handler_installed = Installation::Uninstalled;
}

void RunCodeHandler(const Core::CPUThreadGuard& guard)
{
  if (!Config::AreCheatsEnabled())
    return;

  // NOTE: Need to release the lock because of GUI deadlocks with PanicAlert in HostWrite_*
  {
    std::lock_guard codes_lock(s_active_codes_lock);
    if (s_code_handler_installed != Installation::Installed)
    {
      // Don't spam retry if the install failed. The corrupt / missing disk file is not likely to be
      // fixed within 1 frame of the last error.
      if (s_active_codes.empty() || s_code_handler_installed == Installation::Failed)
        return;
      s_code_handler_installed = InstallCodeHandlerLocked(guard);

      // A warning was already issued for the install failing
      if (s_code_handler_installed != Installation::Installed)
        return;
    }
  }

  auto& ppc_state = guard.GetSystem().GetPPCState();

  // We always do this to avoid problems with the stack since we're branching in random locations.
  // Even with function call return hooks (PC == LR), hand coded assembler won't necessarily
  // follow the ABI. [Volatile FPR, GPR, CR may not be volatile]
  // The codehandler will STMW all of the GPR registers, but we need to fix the Stack's Red
  // Zone, the LR, PC (return address) and the volatile floating point registers.
  // Build a function call stack frame.
  u32 SFP = ppc_state.gpr[1];                     // Stack Frame Pointer
  ppc_state.gpr[1] -= 256;                        // Stack's Red Zone
  ppc_state.gpr[1] -= 16 + 2 * 14 * sizeof(u64);  // Our stack frame
                                                  // (HLE_Misc::GeckoReturnTrampoline)
  ppc_state.gpr[1] -= 8;                          // Fake stack frame for codehandler
  ppc_state.gpr[1] &= 0xFFFFFFF0;                 // Align stack to 16bytes
  u32 SP = ppc_state.gpr[1];                      // Stack Pointer
  PowerPC::MMU::HostWrite<u32>(guard, SP + 8, SP);
  // SP + 4 is reserved for the codehandler to save LR to the stack.
  PowerPC::MMU::HostWrite<u32>(guard, SFP, SP + 8);  // Real stack frame
  PowerPC::MMU::HostWrite<u32>(guard, ppc_state.pc, SP + 12);
  PowerPC::MMU::HostWrite<u32>(guard, LR(ppc_state), SP + 16);
  PowerPC::MMU::HostWrite<u32>(guard, ppc_state.cr.Get(), SP + 20);
  // Registers FPR0->13 are volatile
  for (u32 i = 0; i < 14; ++i)
  {
    PowerPC::MMU::HostWrite<u64>(guard, ppc_state.ps[i].PS0AsU64(), SP + 24 + 2 * i * sizeof(u64));
    PowerPC::MMU::HostWrite<u64>(guard, ppc_state.ps[i].PS1AsU64(),
                                 SP + 24 + (2 * i + 1) * sizeof(u64));
  }
  DEBUG_LOG_FMT(ACTIONREPLAY,
                "GeckoCodes: Initiating phantom branch-and-link. "
                "PC = {:#010x}, SP = {:#010x}, SFP = {:#010x}",
                ppc_state.pc, SP, SFP);
  LR(ppc_state) = HLE_TRAMPOLINE_ADDRESS;
  ppc_state.pc = ppc_state.npc = ENTRY_POINT;
}

static u32 MakeBranch(u32 from, u32 to)
{
  return 0x48000000 | ((to - from) & 0x03fffffc);
}

// This is normally handled by a codehandler.bin PowerPC, but would be pretty hefty to run twice.
// Adding a lightweight C++ handler here to only have cases for what we need.
std::optional<CodePatches> GetCodePatches(const GeckoCode& code, u32 list_address)
{
  CodePatches patches;
  const std::vector<GeckoCode::Code>& lines = code.codes;
  for (size_t i = 0; i < lines.size(); ++i)
  {
    const u32 data = lines[i].data;
    const u32 address = 0x80000000 | (lines[i].address & 0x01ffffff);
    const size_t lines_left = lines.size() - i - 1;
    switch (lines[i].address >> 24 & 0xfe)
    {
    case 0x00:  // Fill with a byte
      for (u32 n = 0; n <= data >> 16; ++n)
        patches.writes.push_back({address + n, data & 0xff, 1});
      break;

    case 0x02:  // Fill with two bytes
      for (u32 n = 0; n <= data >> 16; ++n)
        patches.writes.push_back({address + n * 2, data & 0xffff, 2});
      break;

    case 0x04:  // Write four bytes
      patches.writes.push_back({address & ~3u, data, 4});
      break;

    case 0x06:  // Write a string of bytes, which are in the lines after this one
    {
      const size_t string_lines = (size_t{data} + CODE_SIZE - 1) / CODE_SIZE;
      if (string_lines > lines_left)
        return std::nullopt;
      for (u32 n = 0; n < data; ++n)
      {
        const GeckoCode::Code& line = lines[i + 1 + n / CODE_SIZE];
        const u32 word = n % CODE_SIZE < 4 ? line.address : line.data;
        patches.writes.push_back({address + n, word >> (24 - n % 4 * 8) & 0xff, 1});
      }
      i += string_lines;
      break;
    }

    case 0xc2:  // Hook: jump to the instructions in the lines after this one, then jump back
    {
      if (data == 0 || data > lines_left)
        return std::nullopt;
      const u32 hook = address & ~3u;
      const u32 hook_code = list_address + static_cast<u32>(i + 1) * CODE_SIZE;
      for (u32 n = 0; n < data; ++n)
      {
        const GeckoCode::Code& line = lines[i + 1 + n];
        patches.hook_code.push_back({hook_code + n * CODE_SIZE, line.address, 4});
        // The very last word is where the jump back goes, so we don't know what's in it.
        if (n + 1 != data)
          patches.hook_code.push_back({hook_code + n * CODE_SIZE + 4, line.data, 4});
      }
      const u32 jump_back = hook_code + data * CODE_SIZE - 4;
      patches.writes.push_back({jump_back, MakeBranch(jump_back, hook + 4), 4});
      patches.writes.push_back({hook, MakeBranch(hook, hook_code), 4});
      i += data;
      break;
    }

    case 0xe0:  // Reset the code handler's state, and we don't keep any
      if (lines[i].address != 0xe0000000 || (data != 0 && data != 0x80008000))
        return std::nullopt;
      break;

    default:
      return std::nullopt;
    }
  }
  return patches;
}

static bool IsInMemory(const Core::CPUThreadGuard& guard, const CodePatches::Write& write)
{
  switch (write.size)
  {
  case 1:
    return PowerPC::MMU::HostRead<u8>(guard, write.address) == write.value;
  case 2:
    return PowerPC::MMU::HostRead<u16>(guard, write.address) == write.value;
  default:
    return PowerPC::MMU::HostRead<u32>(guard, write.address) == write.value;
  }
}

static void ApplyPatches(const Core::CPUThreadGuard& guard, const CodePatches& patches)
{
  auto& system = guard.GetSystem();
  for (const CodePatches::Write& write : patches.writes)
  {
    if (!PowerPC::MMU::HostIsRAMAddress(guard, write.address) || IsInMemory(guard, write))
      continue;

    if (write.size == 1)
      PowerPC::MMU::HostWrite<u8>(guard, write.value, write.address);
    else if (write.size == 2)
      PowerPC::MMU::HostWrite<u16>(guard, write.value, write.address);
    else
      PowerPC::MMU::HostWrite<u32>(guard, write.value, write.address);

    // This might be an instruction that already ran, so make sure the new one gets picked up.
    system.GetPPCState().iCache.Invalidate(system.GetMemory(), system.GetJitInterface(),
                                           write.address);
  }
}

// Everything here is decided from the game's memory and the synced codes. Rollback can replay any
// frame and every player has to get the same result, so don't keep track of anything on our side.
void ApplyCodesAfterModHandler(const Core::CPUThreadGuard& guard)
{
  static const u32 s_code_list_address =
      GetCodeListAddress(File::GetSize(File::GetSysDirectory() + GECKO_CODE_HANDLER));

  // The handler loads the address of its code list with these two instructions (lis and ori). If
  // it's still ours, then the handler is too and it just applied our codes.
  constexpr u32 LOAD_LIST_ADDRESS = INSTALLER_BASE_ADDRESS + 0x104;
  const u32 load_high = 0x3de00000 | s_code_list_address >> 16;
  const u32 load_low = 0x61ef0000 | (s_code_list_address & 0xffff);
  if (PowerPC::MMU::HostRead<u32>(guard, LOAD_LIST_ADDRESS) == load_high &&
      PowerPC::MMU::HostRead<u32>(guard, LOAD_LIST_ADDRESS + 4) == load_low)
  {
    return;
  }

  // Like RunCodeHandler, don't hold the lock while we write to memory.
  std::vector<std::pair<std::string, std::optional<CodePatches>>> codes;
  {
    std::lock_guard codes_lock(s_active_codes_lock);
    if (!Config::AreCheatsEnabled() || s_code_handler_installed != Installation::Installed)
      return;

    u32 address = s_code_list_address + CODE_SIZE;
    for (const GeckoCode& code : s_active_codes)
    {
      if (!DoesCodeFit(code, address))
        continue;
      codes.emplace_back(code.name, GetCodePatches(code, address));
      address += static_cast<u32>(code.codes.size()) * CODE_SIZE;
    }
  }

  for (const auto& [name, patches] : codes)
  {
    if (!patches)
    {
      if (s_logged_codes.insert(name).second)
      {
        ERROR_LOG_FMT(ACTIONREPLAY,
                      "\"{}\" has no effect. The mod replaced the code handler, and we can only "
                      "apply code types 00, 02, 04, 06, C2 and E0 without it.",
                      name);
      }
      continue;
    }

    // Jumping into something that isn't our code would crash the game.
    const bool hook_code_intact = std::ranges::all_of(
        patches->hook_code, [&](const auto& write) { return IsInMemory(guard, write); });
    if (!hook_code_intact)
    {
      if (s_logged_codes.insert(name).second)
      {
        ERROR_LOG_FMT(ACTIONREPLAY, "\"{}\" has no effect. The mod overwrote it in memory.", name);
      }
      continue;
    }

    ApplyPatches(guard, *patches);
  }
}

}  // namespace Gecko
