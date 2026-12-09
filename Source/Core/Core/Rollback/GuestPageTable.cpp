// Copyright 2026 BrawlbackTeam
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Rollback/GuestPageTable.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>

#include "Common/Logging/Log.h"
#include "Common/Swap.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/Rollback/DirtyBitmap.h"
#include "Core/System.h"

namespace Rollback::GuestPages
{
namespace
{
constexpr u32 MEM2_PHYSICAL = 0x10000000;
constexpr u32 BAT_BLOCK_SHIFT = 17;  // 128 KiB
constexpr u32 PTE_V = 0x80000000;
constexpr u32 PTE_H = 0x40;
constexpr u32 PTE_R = 0x100;
constexpr u32 PTE_C = 0x80;
constexpr u32 WIMG_I = 0b0100;
// After the game changes its data BATs, tracking waits this many collections for them to settle
// (a launcher booting the game changes them several times) before the table is built again. More
// than a rollback reaches back, so that loads land on states with the BATs the table is for.
constexpr u32 RESUME_AFTER_COLLECTIONS = 60;

u32 ReadBE(const u8* p)
{
  u32 v;
  std::memcpy(&v, p, sizeof(v));
  return Common::swap32(v);
}

void WriteBE(u8* p, u32 v)
{
  v = Common::swap32(v);
  std::memcpy(p, &v, sizeof(v));
}

u32 Vsid(u32 logical)
{
  return VSID_BASE | (logical >> 28);
}

u32 GroupOffset(u32 hash, size_t table_size)
{
  return (hash << 6) & (static_cast<u32>(table_size) - 1) & ~0x3Fu;
}

u32 FirstWord(u32 vsid, bool secondary, u32 logical)
{
  return PTE_V | (vsid << 7) | (secondary ? PTE_H : 0) | ((logical >> 22) & 0x3F);
}

u32 Hash(u32 vsid, u32 logical)
{
  return vsid ^ ((logical >> PAGE_SHIFT) & 0xFFFF);
}

struct BatBlock
{
  u32 logical;
  u32 physical;
  u32 size;
  u32 wimg;
  u32 pp;
};

BatBlock Decode(const Bat& bat)
{
  const u32 bl = (bat.upper >> 2) & 0x7FF;
  return {bat.upper & 0xFFFE0000, bat.lower & 0xFFFE0000, (bl + 1) << BAT_BLOCK_SHIFT,
          (bat.lower >> 3) & 0xF, bat.lower & 3};
}

bool Valid(const Bat& bat)
{
  return (bat.upper & 3) != 0;
}

}  // namespace

bool IsRam(const RamLayout& ram, u32 physical)
{
  return physical < ram.mem1_size ||
         (physical >= MEM2_PHYSICAL && physical - MEM2_PHYSICAL < ram.mem2_size);
}

bool MapsCachedRam(const RamLayout& ram, const Bat& bat)
{
  if (!Valid(bat))
    return false;
  const BatBlock b = Decode(bat);
  return (b.wimg & WIMG_I) == 0 && IsRam(ram, b.physical);
}

Plan Build(const RamLayout& ram, std::span<const Bat> dbats, std::span<u8> table)
{
  Plan plan;
  if (!ValidTableSize(table.size()))
  {
    plan.refusal = fmt::format("a table of {:#x} bytes", table.size());
    return plan;
  }
  std::fill(table.begin(), table.end(), u8{0});

  struct Entry
  {
    u32 logical;
    u32 physical;
    u32 second;
  };
  std::vector<Entry> entries;
  // Two BATs can map the same block.
  std::vector<bool> mapped(2u << 16, false);
  for (size_t n = 0; n < dbats.size(); ++n)
  {
    if (!MapsCachedRam(ram, dbats[n]))
      continue;
    const BatBlock b = Decode(dbats[n]);
    const u32 segment = b.logical >> 28;
    if ((segment != 8 && segment != 9) || ((b.logical + b.size - 1) >> 28) != segment)
    {
      plan = {};
      plan.refusal = fmt::format("DBAT{} maps cached RAM at {:08x}, outside segments 8 and 9", n,
                                 b.logical);
      std::fill(table.begin(), table.end(), u8{0});
      return plan;
    }
    plan.bats_off |= static_cast<u8>(1u << n);

    for (u32 off = 0; off < b.size; off += PAGE_SIZE)
    {
      const u32 physical = b.physical + off;
      if (!IsRam(ram, physical))
        continue;
      const u32 logical = b.logical + off;
      const size_t key = ((segment - 8) << 16) | ((logical >> PAGE_SHIFT) & 0xFFFF);
      if (mapped[key])
        continue;
      mapped[key] = true;
      entries.push_back({logical, physical, (physical & 0xFFFFF000) | PTE_R | (b.wimg << 3) | b.pp});
    }
  }

  // Placed in address order, not BAT order, so that a page keeps its slot when the table is built
  // again for other BATs, and only the pages that changed are mapped again.
  std::ranges::sort(entries, {}, &Entry::logical);
  for (const Entry& e : entries)
  {
    const u32 vsid = Vsid(e.logical);
    bool placed = false;
    for (int h = 0; h < 2 && !placed; ++h)
    {
      const u32 hash = h == 0 ? Hash(vsid, e.logical) : ~Hash(vsid, e.logical);
      const u32 group = GroupOffset(hash, table.size());
      for (u32 slot = 0; slot < 8; ++slot)
      {
        u8* const entry = table.data() + group + slot * 8;
        if (ReadBE(entry) & PTE_V)
          continue;
        WriteBE(entry, FirstWord(vsid, h == 1, e.logical));
        WriteBE(entry + 4, e.second);
        plan.pages.push_back({e.logical, e.physical, group + slot * 8});
        placed = true;
        break;
      }
    }
    if (!placed)
    {
      plan = {};
      plan.refusal =
          fmt::format("no free entry for {:08x} (both of its groups are full)", e.logical);
      plan.full = true;
      std::fill(table.begin(), table.end(), u8{0});
      return plan;
    }
  }
  if (plan.pages.empty())
    plan.refusal = "no data BAT maps cached RAM";
  return plan;
}

Plan BuildSized(const RamLayout& ram, std::span<const Bat> dbats, std::vector<u8>& table)
{
  const u64 pages = (u64{ram.mem1_size} + ram.mem2_size) >> PAGE_SHIFT;
  u64 size = TABLE_MIN_SIZE;
  while (size < pages * 8)
    size *= 2;
  for (; size <= TABLE_MAX_SIZE; size *= 2)
  {
    table.assign(size, 0);
    Plan plan = Build(ram, dbats, table);
    if (!plan.full)
      return plan;
  }
  table.clear();
  Plan plan;
  plan.refusal = "RAM too large for a page table";
  return plan;
}

std::optional<u32> FindEntry(std::span<const u8> table, u32 logical)
{
  if (!ValidTableSize(table.size()))
    return std::nullopt;
  const u32 vsid = Vsid(logical);
  for (int h = 0; h < 2; ++h)
  {
    const u32 hash = h == 0 ? Hash(vsid, logical) : ~Hash(vsid, logical);
    const u32 group = GroupOffset(hash, table.size());
    const u32 want = FirstWord(vsid, h == 1, logical);
    for (u32 slot = 0; slot < 8; ++slot)
    {
      if (ReadBE(table.data() + group + slot * 8) == want)
        return group + slot * 8;
    }
  }
  return std::nullopt;
}

std::optional<u32> Walk(std::span<const u8> table, u32 logical)
{
  const auto entry = FindEntry(table, logical);
  if (!entry)
    return std::nullopt;
  return (ReadBE(table.data() + *entry + 4) & 0xFFFFF000) | (logical & (PAGE_SIZE - 1));
}

namespace
{
std::optional<bool> s_requested_for_test;
std::optional<u32> s_keep_for_test;
}

void SetRequestedForTest(std::optional<bool> requested)
{
  s_requested_for_test = requested;
}

void SetKeepForTest(std::optional<u32> keep)
{
  s_keep_for_test = keep;
}

u32 KeepCollections()
{
  // Shorter keeps fault more without marking much less: Brawl rewrites most of its written pages
  // every frame.
  return s_keep_for_test ? std::max<u32>(*s_keep_for_test, 1) : 256;
}

bool Requested()
{
  return s_requested_for_test.value_or(true);
}

std::atomic<bool> g_active{false};

namespace
{
struct State
{
  bool armed = false;
  bool suspended = false;  // the game changed its data BATs; the JIT marks writes meanwhile
  u32 resume_wait = 0;     // collections left before the table is built again; 0 waits for a change
  bool applying = false;   // Arm or Disarm is writing the BATs
  std::function<bool(u32 physical)> tracked;
  RamLayout ram;
  u32 host_shift = PAGE_SHIFT;
  std::vector<Page> pages;
  u8 bats_off = 0;
  std::vector<Bat> source;  // the data BATs the table was built for
  u32 saved_sdr1 = 0;
  u32 saved_sr8 = 0;
  u32 saved_sr9 = 0;
  uintptr_t last_fault = 0;
  u64 collections = 0;
  u64 last_ticks = ~0ULL;
  u64 last_loads = ~0ULL;
};
State s;

std::mutex s_stats_mutex;
Stats s_stats;
std::atomic<u64> s_c_bit_faults{0};
std::atomic<u64> s_loads{0};

u32 DbatSpr(size_t n)
{
  return static_cast<u32>(n < 4 ? SPR_DBAT0U + 2 * n : SPR_DBAT4U + 2 * (n - 4));
}

size_t DbatCount(const PowerPC::PowerPCState& ppc)
{
  return HID4(ppc).SBE ? 8 : 4;
}

void InvalidateDataTLB(PowerPC::PowerPCState& ppc)
{
  for (auto& entry : ppc.tlb[PowerPC::DATA_TLB_INDEX])
    entry.Invalidate();
}

void MarkPage(JITDirtyBitmap& bitmap, u32 physical)
{
  const std::size_t first = (physical & 0x1FFFFFFFu) >> DIRTY_PAGE_SHIFT;
  for (std::size_t i = 0; i < PAGE_SIZE / DIRTY_PAGE_SIZE; ++i)
    bitmap.Mark(first + i);
}

std::vector<Bat> ReadDbats(const PowerPC::PowerPCState& ppc)
{
  std::vector<Bat> dbats(DbatCount(ppc));
  for (size_t n = 0; n < dbats.size(); ++n)
    dbats[n] = {ppc.spr[DbatSpr(n)], ppc.spr[DbatSpr(n) + 1]};
  return dbats;
}

struct Table
{
  std::vector<u8> bytes;
  std::vector<Page> pages;  // tracked ones, by entry offset
  u64 untracked = 0;
  u8 bats_off = 0;
  std::string refusal;
};

Table BuildTable(const RamLayout& ram, std::span<const Bat> dbats, u32 host_shift,
                 const std::function<bool(u32 physical)>& tracked)
{
  Table t;
  Plan plan = BuildSized(ram, dbats, t.bytes);
  if (!plan.refusal.empty())
  {
    t.refusal = std::move(plan.refusal);
    return t;
  }
  t.bats_off = plan.bats_off;
  // A host page is writable only while every guest page in it is, so they are tracked together.
  std::unordered_set<u32> tracked_host_pages;
  for (const Page& page : plan.pages)
  {
    if (!tracked || tracked(page.physical))
      tracked_host_pages.insert(page.logical >> host_shift);
  }
  // Untracked pages start with C set, so they stay writable and are never collected.
  for (const Page& page : plan.pages)
  {
    if (tracked_host_pages.contains(page.logical >> host_shift))
    {
      t.pages.push_back(page);
      continue;
    }
    u8* const second = t.bytes.data() + page.entry_offset + 4;
    WriteBE(second, ReadBE(second) | PTE_C);
    ++t.untracked;
  }
  // Sorted so Collect reads the table sequentially.
  std::ranges::sort(t.pages, {}, &Page::entry_offset);
  return t;
}
}  // namespace

bool HidesDataBat(size_t n)
{
  return s.armed && !s.suspended && (s.bats_off >> n & 1) != 0;
}

bool SkipJitMarks(u32 feature_flags)
{
  return Active() && (feature_flags & FEATURE_FLAG_MSR_DR) != 0;
}

void Arm(Core::System& system, const std::function<bool(u32 physical)>& tracked)
{
  if (!Requested() || s.armed)
    return;

  auto& memory = system.GetMemory();
  auto& ppc = system.GetPPCState();
  auto& mmu = system.GetMMU();

  const auto refuse = [](std::string_view why) {
    WARN_LOG_FMT(CORE, "Rollback guest pages: not used ({}); the JIT marks writes", why);
  };
  if (!Core::IsCPUThread())
    return refuse("not on the CPU thread");
  if (ppc.spr[SPR_SDR] != 0)
    return refuse("the game has a page table of its own");
  // Without host mappings for page table translations, every access to RAM would be slow.
  if (!system.GetJitInterface().WantsPageTableMappings())
    return refuse("page table fastmem is off");

  const RamLayout ram{memory.GetRamSizeReal(), memory.GetEXRAM() ? memory.GetExRamSizeReal() : 0};
  if (ram.mem1_size > MEM2_PHYSICAL || u64{MEM2_PHYSICAL} + ram.mem2_size > TABLE_PHYSICAL)
    return refuse("RAM reaches the table's address");
  const std::vector<Bat> dbats = ReadDbats(ppc);
  u32 host_shift = PAGE_SHIFT;
  const u32 host_page_size = std::max<u32>(memory.GetHostPageSize(), PAGE_SIZE);
  while ((1u << host_shift) < host_page_size)
    ++host_shift;
  Table built = BuildTable(ram, dbats, host_shift, tracked);
  if (!built.refusal.empty())
    return refuse(built.refusal);
  const std::vector<u8>& table = built.bytes;
  const u64 untracked = built.untracked;

  s = {};
  s.ram = ram;
  s.tracked = tracked;
  s.host_shift = host_shift;
  s.pages = std::move(built.pages);
  s.bats_off = built.bats_off;
  s.source = dbats;
  s.saved_sdr1 = ppc.spr[SPR_SDR];
  s.saved_sr8 = ppc.sr[8];
  s.saved_sr9 = ppc.sr[9];

  const std::span<u8> installed = memory.SetPrivateRange(TABLE_PHYSICAL, u32(table.size()));
  if (installed.size() != table.size())
  {
    s = {};
    return refuse("no memory for the table");
  }
  std::ranges::copy(table, installed.begin());
  s.applying = true;
  // Install the table and segments before hiding the BATs.
  ppc.spr[SPR_SDR] = TABLE_PHYSICAL | HtabMask(table.size());
  mmu.SDRUpdated();
  ppc.sr[8] = VSID_BASE | 8;
  ppc.sr[9] = VSID_BASE | 9;
  mmu.SRUpdated();
  InvalidateDataTLB(ppc);
  // Set before DBATUpdated so the recompiled blocks skip their marks, and so it hides the BATs.
  g_active.store(true, std::memory_order_release);
  s.armed = true;
  mmu.DBATUpdated();
  s.applying = false;

  {
    std::lock_guard lk(s_stats_mutex);
    s_stats = {};
    s_stats.armed = true;
    s_stats.pages = s.pages.size();
    s_stats.untracked = untracked;
  }
  s_c_bit_faults.store(0, std::memory_order_relaxed);
  NOTICE_LOG_FMT(CORE,
                 "Rollback guest pages: on, {} pages tracked and {} untracked through a {} KiB "
                 "table at {:08x}, data BATs off {:02x}",
                 s.pages.size(), untracked, table.size() / 1024, TABLE_PHYSICAL, s.bats_off);
}

void Disarm(Core::System& system)
{
  // Disarming changes the BATs and mappings, which can come back here through DirtyPages.
  if (!s.armed || s.applying)
    return;

  auto& memory = system.GetMemory();
  auto& ppc = system.GetPPCState();
  auto& mmu = system.GetMMU();

  s.applying = true;
  // Cleared before DBATUpdated so the recompiled blocks mark again and the BATs show.
  g_active.store(false, std::memory_order_release);
  s.bats_off = 0;
  mmu.DBATUpdated();
  ppc.sr[8] = s.saved_sr8;
  ppc.sr[9] = s.saved_sr9;
  mmu.SRUpdated();
  ppc.spr[SPR_SDR] = s.saved_sdr1;
  mmu.SDRUpdated();
  InvalidateDataTLB(ppc);
  memory.SetPrivateRange(0, 0);
  s.applying = false;

  const Stats stats = GetStats();
  NOTICE_LOG_FMT(CORE,
                 "Rollback guest pages: off{}; {} collections ({} skipped), {} pages marked, {} "
                 "cleared, {} faults, {} remaps, {} suspensions, {} us collecting",
                 s.suspended ? " (suspended)" : "", stats.collects, stats.skipped,
                 stats.collect_pages_total, stats.collect_cleared_total, stats.c_bit_faults,
                 stats.remaps, stats.suspensions, stats.collect_us_total);
  s = {};
  std::lock_guard lk(s_stats_mutex);
  s_stats.armed = false;
}

void Forget()
{
  g_active.store(false, std::memory_order_release);
  s = {};
  std::lock_guard lk(s_stats_mutex);
  s_stats.armed = false;
}

namespace
{
// Builds the table for the BATs the game has settled on.
void Resume(Core::System& system)
{
  auto& ppc = system.GetPPCState();
  const std::vector<Bat> dbats = ReadDbats(ppc);
  const std::span<u8> live = system.GetMemory().GetPrivateRange();
  Table built = BuildTable(s.ram, dbats, s.host_shift, s.tracked);
  // The snapshots hold SDR1, so the table keeps its size.
  if (!built.refusal.empty() || built.bytes.size() != live.size())
  {
    WARN_LOG_FMT(CORE, "Rollback guest pages: not used for these data BATs ({}); the JIT marks writes",
                 built.refusal.empty() ? "the table would change size" : built.refusal);
    std::lock_guard lk(s_stats_mutex);
    ++s_stats.refused;
    return;
  }
  std::ranges::copy(built.bytes, live.begin());
  s.pages = std::move(built.pages);
  s.bats_off = built.bats_off;
  s.source = dbats;
  s.suspended = false;
  s.last_ticks = ~0ULL;
  InvalidateDataTLB(ppc);
  auto& mmu = system.GetMMU();
  s.applying = true;
  // The MMU's copy of the table first: DBATUpdated maps the pages from it once the BATs are hidden.
  mmu.PageTableUpdated();
  // Set before DBATUpdated so the recompiled blocks skip their marks.
  g_active.store(true, std::memory_order_release);
  mmu.DBATUpdated();
  s.applying = false;

  INFO_LOG_FMT(CORE,
               "Rollback guest pages: on again, {} pages tracked and {} untracked, data BATs off "
               "{:02x}",
               s.pages.size(), built.untracked, s.bats_off);
  std::lock_guard lk(s_stats_mutex);
  s_stats.pages = s.pages.size();
  s_stats.untracked = built.untracked;
}
}  // namespace

void Collect(Core::System& system)
{
  if (!s.armed)
    return;

  const auto start = std::chrono::steady_clock::now();
  if (s.suspended)
  {
    if (Core::IsCPUThread() && s.resume_wait != 0 && --s.resume_wait == 0)
      Resume(system);
    return;
  }
  auto& bitmap = JITDirtyBitmap::Get();

  // Clearing C changes the MMU's state, so only the CPU thread does it. Anywhere else, marking
  // every page with C set is enough: nothing is missed, the pages just stay marked longer.
  const bool clear = Core::IsCPUThread();
  if (clear)
  {
    s.last_fault = 0;
    // Nothing can have been written if no guest code ran since the last collection, as with a
    // restore straight after a snapshot. Restores rewind the ticks, so they always force a full
    // collection.
    const u64 ticks = system.GetCoreTiming().GetTicks();
    const u64 loads = s_loads.load(std::memory_order_acquire);
    if (ticks == s.last_ticks && loads == s.last_loads)
    {
      std::lock_guard lk(s_stats_mutex);
      ++s_stats.skipped;
      return;
    }
    s.last_ticks = ticks;
    s.last_loads = loads;
  }

  auto& mmu = system.GetMMU();
  u8* const table = system.GetMemory().GetPrivateRange().data();
  const u32 keep = KeepCollections();
  const u64 collection = clear ? s.collections++ : s.collections;
  u64 written = 0;
  u64 cleared = 0;
  bool remap = false;
  for (const Page& page : s.pages)
  {
    u8* const second = table + page.entry_offset + 4;
    const u32 w = ReadBE(second);
    if (!(w & PTE_C))
      continue;
    MarkPage(bitmap, page.physical);
    ++written;
    if (!clear || !ClearsAt(collection, page.logical >> s.host_shift, keep))
      continue;
    WriteBE(second, w & ~PTE_C);
    ++cleared;
    if (!mmu.ClearChangedBit(page.logical, page.entry_offset))
      remap = true;
  }
  if (cleared != 0)
  {
    // Otherwise a slow store that hits the TLB wouldn't set C again.
    InvalidateDataTLB(system.GetPPCState());
    if (remap)
      mmu.PageTableUpdated();
  }

  const u64 us = static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                      std::chrono::steady_clock::now() - start)
                                      .count());
  std::lock_guard lk(s_stats_mutex);
  ++s_stats.collects;
  s_stats.collect_pages_total += written;
  s_stats.collect_pages_max = std::max(s_stats.collect_pages_max, written);
  s_stats.collect_cleared_total += cleared;
  s_stats.remaps += remap ? 1 : 0;
  s_stats.collect_us_total += us;
  s_stats.collect_us_max = std::max(s_stats.collect_us_max, us);
}

void OnDBATsChanged(Core::System& system)
{
  if (!s.armed || s.applying)
    return;
  if (s.suspended)
  {
    // Still settling.
    s.resume_wait = RESUME_AFTER_COLLECTIONS;
    return;
  }
  auto& ppc = system.GetPPCState();
  if (std::ranges::equal(ReadDbats(ppc), s.source, [](const Bat& a, const Bat& b) {
        return a.upper == b.upper && a.lower == b.lower;
      }))
  {
    return;
  }

  // The game changed its data BATs, or a state from before such a change was loaded. Stores
  // through a BAT don't set C bits, so the JIT marks writes until the BATs settle. Pages written
  // since the last collection are marked now, and the table is emptied so that only the game's
  // BATs translate.
  auto& bitmap = JITDirtyBitmap::Get();
  const std::span<u8> live = system.GetMemory().GetPrivateRange();
  for (const Page& page : s.pages)
  {
    if (ReadBE(live.data() + page.entry_offset + 4) & PTE_C)
      MarkPage(bitmap, page.physical);
  }
  g_active.store(false, std::memory_order_release);
  s.suspended = true;
  s.resume_wait = RESUME_AFTER_COLLECTIONS;
  std::ranges::fill(live, u8{0});
  InvalidateDataTLB(ppc);
  // DBATUpdated, which called this, maps the pages again from the MMU's copy of the table.
  s.applying = true;
  system.GetMMU().PageTableUpdated();
  s.applying = false;
  s.last_fault = 0;

  INFO_LOG_FMT(CORE, "Rollback guest pages: the data BATs changed; the JIT marks writes until "
                     "they settle");
  std::lock_guard lk(s_stats_mutex);
  ++s_stats.suspensions;
}

void OnStateLoad()
{
  s_loads.fetch_add(1, std::memory_order_acq_rel);
}

bool HandleFault(Core::System& system, uintptr_t host_address)
{
  if (!Active())
    return false;
  // A second fault on the same address means the page didn't become writable. Let the JIT
  // backpatch it to the slow path.
  if (host_address == s.last_fault)
  {
    s.last_fault = 0;
    return false;
  }
  if (!system.GetMMU().SetChangedBitAtFault(host_address))
    return false;
  s.last_fault = host_address;
  s_c_bit_faults.fetch_add(1, std::memory_order_relaxed);
  return true;
}

Stats GetStats()
{
  std::lock_guard lk(s_stats_mutex);
  Stats out = s_stats;
  out.c_bit_faults = s_c_bit_faults.load(std::memory_order_relaxed);
  return out;
}

}  // namespace Rollback::GuestPages
