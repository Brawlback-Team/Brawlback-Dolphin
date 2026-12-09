// Copyright 2026 BrawlbackTeam
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Common/Swap.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/Memmap.h"
#include "Core/MemTools.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/Rollback/DirtyBitmap.h"
#include "Core/Rollback/GuestPageTable.h"
#include "Core/System.h"

#include "../StubJit.h"

#include <gtest/gtest.h>

namespace GP = Rollback::GuestPages;

namespace
{
constexpr u32 CACHED = 0b0010;    // M
constexpr u32 UNCACHED = 0b0101;  // I, G
constexpr u32 MiB = 0x100000;

GP::Bat MakeBat(u32 logical, u32 physical, u32 size, u32 wimg)
{
  const u32 bl = (size >> 17) - 1;
  return {(logical & 0xFFFE0000) | (bl << 2) | 3, (physical & 0xFFFE0000) | (wimg << 3) | 2};
}

// Brawl's data BATs after OSInit.
std::array<GP::Bat, 8> BrawlBats()
{
  return {
      MakeBat(0x80000000, 0x00000000, 16 * MiB, CACHED),
      MakeBat(0xC0000000, 0x00000000, 256 * MiB, UNCACHED),
      MakeBat(0x81000000, 0x01000000, 8 * MiB, CACHED),
      MakeBat(0xE0000000, 0xE0000000, 128 * 1024, CACHED),
      MakeBat(0x90000000, 0x10000000, 64 * MiB, CACHED),
      MakeBat(0xD0000000, 0x10000000, 64 * MiB, UNCACHED),
      GP::Bat{},
      GP::Bat{},
  };
}

// The GameCube SDK's data BATs: all of the first 256 MiB, cached and uncached.
std::array<GP::Bat, 4> GameCubeBats()
{
  return {
      MakeBat(0x80000000, 0x00000000, 256 * MiB, CACHED),
      MakeBat(0xC0000000, 0x00000000, 256 * MiB, UNCACHED),
      GP::Bat{},
      GP::Bat{},
  };
}

constexpr GP::RamLayout WII_RAM{24 * MiB, 64 * MiB};
constexpr GP::RamLayout GAMECUBE_RAM{24 * MiB, 0};
constexpr u32 KiB = 1024;
}  // namespace

TEST(GuestPageTable, EveryCachedRamPageHasAnEntry)
{
  std::vector<u8> table(256 * KiB);
  const auto bats = BrawlBats();
  const GP::Plan plan = GP::Build(WII_RAM, bats, table);
  ASSERT_TRUE(plan.refusal.empty()) << plan.refusal;
  EXPECT_EQ(plan.bats_off, 0b10101);  // DBAT0, 2 and 4
  EXPECT_EQ(plan.pages.size(), (24 * MiB + 64 * MiB) / GP::PAGE_SIZE);

  for (u32 off = 0; off < 24 * MiB; off += GP::PAGE_SIZE)
    ASSERT_EQ(GP::Walk(table, 0x80000000 + off), off) << std::hex << off;
  for (u32 off = 0; off < 64 * MiB; off += GP::PAGE_SIZE)
    ASSERT_EQ(GP::Walk(table, 0x90000000 + off), 0x10000000 + off) << std::hex << off;
  EXPECT_EQ(GP::Walk(table, 0x80001234), 0x00001234u);
  EXPECT_FALSE(GP::Walk(table, 0x81800000));  // past MEM1
  EXPECT_FALSE(GP::Walk(table, 0xC0000000));  // uncached, left on its BAT

  // WIMG and PP come from the BAT, R is set and C is clear.
  const auto entry = GP::FindEntry(table, 0x90000000);
  ASSERT_TRUE(entry);
  u32 second;
  std::memcpy(&second, table.data() + *entry + 4, 4);
  second = Common::swap32(second);
  EXPECT_EQ(second, 0x10000000u | 0x100 | (CACHED << 3) | 2);
}

TEST(GuestPageTable, ABlockTwoBatsMapIsMappedOnce)
{
  std::vector<u8> table(256 * KiB);
  auto bats = BrawlBats();
  bats[6] = bats[4];
  const GP::Plan plan = GP::Build(WII_RAM, bats, table);
  ASSERT_TRUE(plan.refusal.empty()) << plan.refusal;
  EXPECT_EQ(plan.bats_off, 0b1010101);
  EXPECT_EQ(plan.pages.size(), (24 * MiB + 64 * MiB) / GP::PAGE_SIZE);
}

TEST(GuestPageTable, Refusals)
{
  std::vector<u8> table(256 * KiB, 0xAA);
  std::array<GP::Bat, 4> bats{MakeBat(0xA0000000, 0x00000000, 16 * MiB, CACHED)};
  GP::Plan plan = GP::Build(WII_RAM, bats, table);
  EXPECT_NE(plan.refusal.find("outside segments 8 and 9"), std::string::npos) << plan.refusal;
  EXPECT_TRUE(plan.pages.empty());
  EXPECT_EQ(plan.bats_off, 0);
  for (u8 b : table)
    ASSERT_EQ(b, 0);

  bats = {MakeBat(0xC0000000, 0x00000000, 256 * MiB, UNCACHED)};
  plan = GP::Build(WII_RAM, bats, table);
  EXPECT_EQ(plan.refusal, "no data BAT maps cached RAM");
}

TEST(GuestPageTable, ATableTooSmallIsFullAndTheSizedBuildGrowsIt)
{
  const auto bats = BrawlBats();
  std::vector<u8> small(64 * KiB);
  const GP::Plan full = GP::Build(WII_RAM, bats, small);
  EXPECT_TRUE(full.full);
  EXPECT_TRUE(full.pages.empty());

  std::vector<u8> table;
  const GP::Plan plan = GP::BuildSized(WII_RAM, bats, table);
  ASSERT_TRUE(plan.refusal.empty()) << plan.refusal;
  EXPECT_EQ(table.size(), 256 * KiB);  // 22528 pages fit in 32768 entries
  EXPECT_EQ(plan.pages.size(), (24 * MiB + 64 * MiB) / GP::PAGE_SIZE);
}

TEST(GuestPageTable, TheTableGrowsWithARamOverride)
{
  const GP::RamLayout ram{64 * MiB, 256 * MiB};
  const std::array<GP::Bat, 4> bats{
      MakeBat(0x80000000, 0x00000000, 256 * MiB, CACHED),
      MakeBat(0x90000000, 0x10000000, 256 * MiB, CACHED),
  };
  std::vector<u8> table;
  const GP::Plan plan = GP::BuildSized(ram, bats, table);
  ASSERT_TRUE(plan.refusal.empty()) << plan.refusal;
  EXPECT_GE(table.size(), 1 * MiB);
  EXPECT_EQ(plan.pages.size(), (64 * MiB + 256 * MiB) / GP::PAGE_SIZE);
  EXPECT_EQ(GP::Walk(table, 0x83FFF010), 0x03FFF010u);
  EXPECT_EQ(GP::Walk(table, 0x9FFFF000), 0x1FFFF000u);
  EXPECT_FALSE(GP::Walk(table, 0x84000000));
}

TEST(GuestPageTable, GameCubeBatsMapMem1Only)
{
  const auto bats = GameCubeBats();
  std::vector<u8> table;
  const GP::Plan plan = GP::BuildSized(GAMECUBE_RAM, bats, table);
  ASSERT_TRUE(plan.refusal.empty()) << plan.refusal;
  EXPECT_EQ(plan.bats_off, 0b1);
  EXPECT_EQ(table.size(), 64 * KiB);
  EXPECT_EQ(plan.pages.size(), 24 * MiB / GP::PAGE_SIZE);
  for (u32 off = 0; off < 24 * MiB; off += GP::PAGE_SIZE)
    ASSERT_EQ(GP::Walk(table, 0x80000000 + off), off) << std::hex << off;
  EXPECT_FALSE(GP::Walk(table, 0x81800000));
}

TEST(GuestPageTable, OnlyTranslatedBlocksLeaveTheirMarks)
{
  EXPECT_FALSE(GP::SkipJitMarks(FEATURE_FLAG_MSR_DR));  // not armed
}

TEST(GuestPageTable, EachPageHasOneTurnInKeepCollections)
{
  for (u64 c = 0; c < 8; ++c)
    EXPECT_TRUE(GP::ClearsAt(c, 3, 1));
  for (u32 page = 0; page < 40; ++page)
  {
    for (u64 first = 0; first < 20; ++first)
    {
      u32 turns = 0;
      for (u64 c = first; c < first + 16; ++c)
        turns += GP::ClearsAt(c, page, 16) ? 1 : 0;
      ASSERT_EQ(turns, 1u) << page << " " << first;
    }
  }
  // Adjacent pages clear at different collections.
  EXPECT_NE(GP::ClearsAt(5, 11, 16), GP::ClearsAt(5, 12, 16));
}

// Uses the real MMU, set up like PageTableHostMappingTest.
class GuestPageTableMMU : public ::testing::Test
{
protected:
  class Jit : public StubJit
  {
  public:
    explicit Jit(Core::System& system) : StubJit(system), m_block_cache(*this) {}
    bool HandleFault(uintptr_t, SContext*) override
    {
      ADD_FAILURE() << "a fault the tracking didn't take";
      return false;
    }
    bool WantsPageTableMappings() const override { return true; }
    JitBaseBlockCache* GetBlockCache() override { return &m_block_cache; }

  private:
    StubBlockCache m_block_cache;
  };

  static void SetUpTestSuite()
  {
    if (!EMM::IsExceptionHandlerSupported())
      GTEST_SKIP() << "no exception handler here";
    SConfig::Init();
    auto& system = Core::System::GetInstance();
    system.SetIsWii(true);
    auto& memory = system.GetMemory();
    memory.Init();
    if (!memory.InitFastmemArena())
    {
      memory.Shutdown();
      GTEST_SKIP() << "InitFastmemArena failed";
    }
    Core::DeclareAsCPUThread();
    EMM::InstallExceptionHandler();
    system.GetJitInterface().SetJit(std::make_unique<Jit>(system));
    s_ready = true;
  }

  static void TearDownTestSuite()
  {
    if (!s_ready)
      return;
    auto& system = Core::System::GetInstance();
    system.GetJitInterface().SetJit(nullptr);
    EMM::UninstallExceptionHandler();
    Core::UndeclareAsCPUThread();
    system.GetMemory().Shutdown();
    system.SetIsWii(false);
    SConfig::Shutdown();
    s_ready = false;
  }

  void SetUp() override
  {
    if (!s_ready)
      GTEST_SKIP();
    auto& system = Core::System::GetInstance();
    auto& ppc = system.GetPPCState();
    system.GetPowerPC().Reset();
    HID4(ppc).SBE = 1;
    const auto bats = BrawlBats();
    for (u32 n = 0; n < bats.size(); ++n)
    {
      const u32 spr = n < 4 ? SPR_DBAT0U + 2 * n : SPR_DBAT4U + 2 * (n - 4);
      ppc.spr[spr] = bats[n].upper;
      ppc.spr[spr + 1] = bats[n].lower;
    }
    for (u32 i = 0; i < 16; ++i)
      ppc.sr[i] = 0x80000000;  // T=1, matches no VSID in the table
    system.GetMMU().SRUpdated();
    system.GetMMU().DBATUpdated();
    ppc.msr.DR = 1;
    ppc.msr.IR = 1;
    system.GetPowerPC().MSRUpdated();
    Rollback::JITDirtyBitmap::Get().Clear();
    GP::SetRequestedForTest(true);
    GP::SetKeepForTest(1);
  }

  void TearDown() override
  {
    if (!s_ready)
      return;
    GP::Disarm(Core::System::GetInstance());
    GP::SetRequestedForTest(std::nullopt);
    GP::SetKeepForTest(std::nullopt);
    Rollback::JITDirtyBitmap::Get().Clear();
  }

  // No guest code runs here, so the ticks never move. Count a load first so the collection
  // isn't skipped.
  static void Collect()
  {
    GP::OnStateLoad();
    GP::Collect(Core::System::GetInstance());
  }

  static std::span<u8> Table() { return Core::System::GetInstance().GetMemory().GetPrivateRange(); }

  static u32 HostPageSize()
  {
    return std::max<u32>(Core::System::GetInstance().GetMemory().GetHostPageSize(), GP::PAGE_SIZE);
  }

  static u32 SecondWord(u32 logical)
  {
    const auto entry = GP::FindEntry(Table(), logical);
    EXPECT_TRUE(entry);
    if (!entry)
      return 0;
    u32 w;
    std::memcpy(&w, Table().data() + *entry + 4, 4);
    return Common::swap32(w);
  }

  static bool Changed(u32 logical) { return (SecondWord(logical) & 0x80) != 0; }

  // Whether every granule of the page at `physical` is marked.
  static bool Marked(u32 physical)
  {
    const u8* const e = Rollback::JITDirtyBitmap::Get().entries;
    for (u32 g = 0; g < GP::PAGE_SIZE / Rollback::DIRTY_PAGE_SIZE; ++g)
    {
      if (!e[(physical >> Rollback::DIRTY_PAGE_SHIFT) + g])
        return false;
    }
    return true;
  }

  static bool AnyMarked(u32 physical)
  {
    const u8* const e = Rollback::JITDirtyBitmap::Get().entries;
    for (u32 g = 0; g < GP::PAGE_SIZE / Rollback::DIRTY_PAGE_SIZE; ++g)
    {
      if (e[(physical >> Rollback::DIRTY_PAGE_SHIFT) + g])
        return true;
    }
    return false;
  }

  static bool s_ready;
};

bool GuestPageTableMMU::s_ready = false;

TEST_F(GuestPageTableMMU, ArmsAndPutsTheMachineBack)
{
  auto& system = Core::System::GetInstance();
  auto& ppc = system.GetPPCState();
  auto& mmu = system.GetMMU();
  const u32 dbat0u = ppc.spr[SPR_DBAT0U];
  const auto dbat_table = mmu.GetDBATTable();

  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  EXPECT_TRUE(GP::SkipJitMarks(FEATURE_FLAG_MSR_DR));
  EXPECT_FALSE(GP::SkipJitMarks(0));  // real mode keeps its marks
  ASSERT_EQ(Table().size(), 256 * KiB);
  EXPECT_EQ(ppc.spr[SPR_SDR], GP::TABLE_PHYSICAL | GP::HtabMask(256 * KiB));
  EXPECT_EQ(ppc.sr[8], GP::VSID_BASE | 8);
  // The BAT registers keep the game's values; the MMU leaves the cached ones out.
  EXPECT_EQ(ppc.spr[SPR_DBAT0U], dbat0u);
  EXPECT_TRUE(GP::HidesDataBat(0));
  EXPECT_FALSE(GP::HidesDataBat(1));

  // The MMU translates the cached views through the table now.
  EXPECT_EQ(mmu.GetTranslatedAddress(0x80001234), 0x00001234u);
  EXPECT_EQ(mmu.GetTranslatedAddress(0x93FFF000), 0x13FFF000u);
  // The uncached view and the locked cache keep their BATs.
  const auto& now = mmu.GetDBATTable();
  EXPECT_EQ(now[0x80000000 >> PowerPC::BAT_INDEX_SHIFT], 0u);
  EXPECT_EQ(now[0x93FE0000 >> PowerPC::BAT_INDEX_SHIFT], 0u);
  EXPECT_EQ(now[0xC0000000 >> PowerPC::BAT_INDEX_SHIFT],
            dbat_table[0xC0000000 >> PowerPC::BAT_INDEX_SHIFT]);
  EXPECT_EQ(now[0xC0000000 >> PowerPC::BAT_INDEX_SHIFT] & PowerPC::BAT_PHYSICAL_BIT, 0u);
  EXPECT_EQ(now[0xE0000000 >> PowerPC::BAT_INDEX_SHIFT],
            dbat_table[0xE0000000 >> PowerPC::BAT_INDEX_SHIFT]);

  GP::Disarm(system);
  EXPECT_FALSE(GP::Active());
  EXPECT_EQ(ppc.spr[SPR_SDR], 0u);
  EXPECT_EQ(ppc.sr[8], 0x80000000u);
  EXPECT_EQ(ppc.spr[SPR_DBAT0U], dbat0u);
  EXPECT_TRUE(mmu.GetDBATTable() == dbat_table);
  EXPECT_TRUE(Table().empty());
}

TEST_F(GuestPageTableMMU, ASlowStoreSetsCAndACollectionMarksItsPage)
{
  auto& system = Core::System::GetInstance();
  auto& mmu = system.GetMMU();
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  Collect();
  Rollback::JITDirtyBitmap::Get().Clear();

  mmu.Write<u32>(0x12345678, 0x80041004);
  EXPECT_TRUE(Changed(0x80041000));
  EXPECT_FALSE(Changed(0x80042000));
  EXPECT_EQ(mmu.Read<u32>(0x80041004), 0x12345678u);

  Rollback::JITDirtyBitmap::Get().Clear();  // the slow path marks on its own
  Collect();
  EXPECT_TRUE(Marked(0x00041000));
  EXPECT_FALSE(AnyMarked(0x00042000));
  EXPECT_FALSE(Changed(0x80041000));

  // The TLB was flushed, so the next store sets C again.
  Rollback::JITDirtyBitmap::Get().Clear();
  mmu.Write<u32>(1, 0x80041008);
  EXPECT_TRUE(Changed(0x80041000));
}

TEST_F(GuestPageTableMMU, AFastStoreFaultsOnceAndRunsAgain)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  Collect();
  Rollback::JITDirtyBitmap::Get().Clear();

  // Access guest memory the way JIT fastmem code does.
  volatile u32* const store = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x91234560);
  volatile u32* const load = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x81000040);
  const u64 faults = GP::GetStats().c_bit_faults;

  EXPECT_EQ(*load, 0u);  // loads don't fault or set C
  EXPECT_FALSE(Changed(0x81000000));

  *store = 0xAABBCCDD;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);
  EXPECT_TRUE(Changed(0x91234000));
  *store = 0x11223344;  // no second fault
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);
  EXPECT_EQ(system.GetMMU().Read<u32>(0x91234560), Common::swap32(0x11223344u));

  Collect();
  EXPECT_TRUE(Marked(0x11234000));
  EXPECT_FALSE(AnyMarked(0x01000000));
  EXPECT_FALSE(Changed(0x91234000));

  // Read-only again without a remap, so the next store faults.
  EXPECT_EQ(GP::GetStats().remaps, 0u);
  *store = 5;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 2);
  EXPECT_TRUE(Changed(0x91234000));
}

TEST_F(GuestPageTableMMU, AWrittenPageStaysWritableAndMarkedUntilItsTurn)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  constexpr u32 keep = 4;
  GP::SetKeepForTest(keep);
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  for (u32 n = 0; n < keep; ++n)
    Collect();
  Rollback::JITDirtyBitmap::Get().Clear();

  volatile u32* const store = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x80420010);
  const u64 faults = GP::GetStats().c_bit_faults;
  *store = 1;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);

  // Marked at every collection until its turn comes.
  u32 cleared_at = keep;
  for (u32 n = 0; n < keep && cleared_at == keep; ++n)
  {
    Collect();
    EXPECT_TRUE(Marked(0x00420000)) << n;
    Rollback::JITDirtyBitmap::Get().Clear();
    if (!Changed(0x80420000))
      cleared_at = n;
    else
      *store = n;  // no fault while writable
  }
  ASSERT_LT(cleared_at, keep);
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);
  EXPECT_EQ(GP::GetStats().remaps, 0u);

  // Read-only after its turn, and not marked until the next store.
  Collect();
  EXPECT_FALSE(AnyMarked(0x00420000));
  *store = 7;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 2);
  EXPECT_EQ(system.GetMMU().Read<u32>(0x80420010), Common::swap32(7u));
}

TEST_F(GuestPageTableMMU, ACollectionOffTheCpuThreadMarksWithoutClearing)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  Collect();
  Rollback::JITDirtyBitmap::Get().Clear();

  volatile u32* const store = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x80420010);
  const u64 faults = GP::GetStats().c_bit_faults;
  *store = 1;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);

  std::thread([&system] { GP::Collect(system); }).join();
  EXPECT_TRUE(Marked(0x00420000));
  EXPECT_TRUE(Changed(0x80420000));
  // Still writable.
  *store = 2;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);

  // The CPU thread clears it.
  Collect();
  EXPECT_FALSE(Changed(0x80420000));
  *store = 3;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 2);
}

TEST_F(GuestPageTableMMU, NoGuestCodeSinceTheLastCollectionSkipsTheTable)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  GP::SetKeepForTest(16);
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  Collect();
  volatile u32* const store = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x80420010);
  *store = 1;
  Collect();
  EXPECT_TRUE(Marked(0x00420000));
  Rollback::JITDirtyBitmap::Get().Clear();

  // Same ticks and no load in between, so this one is skipped.
  const u64 skipped = GP::GetStats().skipped;
  GP::Collect(system);
  EXPECT_EQ(GP::GetStats().skipped, skipped + 1);
  EXPECT_FALSE(AnyMarked(0x00420000));

  // After a load, the same ticks count as new.
  GP::OnStateLoad();
  GP::Collect(system);
  EXPECT_EQ(GP::GetStats().skipped, skipped + 1);
  EXPECT_TRUE(Marked(0x00420000));
}

TEST_F(GuestPageTableMMU, PagesNoSaveReadsAreWritableAndNeverMarked)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  // Only MEM1 is tracked.
  GP::Arm(system, [](u32 physical) { return physical < 0x10000000; });
  ASSERT_TRUE(GP::Active());
  EXPECT_EQ(GP::GetStats().untracked, 64u * 1024 * 1024 / GP::PAGE_SIZE);
  Collect();

  const u64 faults = GP::GetStats().c_bit_faults;
  volatile u32* const mem2 = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x91234560);
  *mem2 = 3;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults);
  EXPECT_EQ(system.GetMMU().Read<u32>(0x91234560), Common::swap32(3u));
  Collect();
  EXPECT_FALSE(AnyMarked(0x11234000));

  volatile u32* const mem1 = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x80420010);
  *mem1 = 3;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);
  Collect();
  EXPECT_TRUE(Marked(0x00420000));
}

TEST_F(GuestPageTableMMU, ChangedBatsSuspendTheTableUntilTheySettle)
{
  auto& system = Core::System::GetInstance();
  auto& ppc = system.GetPPCState();
  auto& mmu = system.GetMMU();
  auto& memory = system.GetMemory();
  GP::SetKeepForTest(16);
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  const u32 sdr = ppc.spr[SPR_SDR];
  Collect();
  Rollback::JITDirtyBitmap::Get().Clear();

  // Written since the last collection.
  volatile u32* const store = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x80420010);
  *store = 1;

  // A launcher booting the game: the game's OS maps MEM1 with one BAT of its own.
  const GP::Bat bat = MakeBat(0x80000000, 0, 32 * MiB, CACHED);
  ppc.spr[SPR_DBAT0L] = bat.lower;
  ppc.spr[SPR_DBAT0U] = bat.upper;
  mmu.DBATUpdated();
  EXPECT_FALSE(GP::Active());
  EXPECT_FALSE(GP::SkipJitMarks(FEATURE_FLAG_MSR_DR));
  EXPECT_EQ(GP::GetStats().suspensions, 1u);
  EXPECT_FALSE(GP::HidesDataBat(0));
  EXPECT_NE(mmu.GetDBATTable()[0x80000000 >> PowerPC::BAT_INDEX_SHIFT], 0u);
  EXPECT_EQ(ppc.spr[SPR_SDR], sdr);
  // The write isn't lost with the table, which is empty now.
  EXPECT_TRUE(Marked(0x00420000));
  EXPECT_FALSE(GP::FindEntry(Table(), 0x80420000));

  for (int n = 0; n < 59; ++n)
    Collect();
  EXPECT_FALSE(GP::Active());
  Collect();
  ASSERT_TRUE(GP::Active());
  EXPECT_TRUE(GP::HidesDataBat(0));
  EXPECT_EQ(mmu.GetDBATTable()[0x80000000 >> PowerPC::BAT_INDEX_SHIFT], 0u);
  EXPECT_EQ(ppc.spr[SPR_SDR], sdr);

  // Stores are tracked through the new table.
  Rollback::JITDirtyBitmap::Get().Clear();
  const u64 faults = GP::GetStats().c_bit_faults;
  *store = 2;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);
  Collect();
  EXPECT_TRUE(Marked(0x00420000));
  EXPECT_EQ(mmu.Read<u32>(0x80420010), Common::swap32(2u));

  GP::Disarm(system);
  EXPECT_EQ(ppc.spr[SPR_DBAT0U], bat.upper);
  EXPECT_NE(mmu.GetDBATTable()[0x80000000 >> PowerPC::BAT_INDEX_SHIFT], 0u);
  EXPECT_EQ(ppc.spr[SPR_SDR], 0u);
}

TEST_F(GuestPageTableMMU, ALoadedStateWithOtherBatsSuspendsTheTable)
{
  auto& system = Core::System::GetInstance();
  auto& ppc = system.GetPPCState();
  auto& mmu = system.GetMMU();
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());

  // The game shrinks its MEM1 BAT to 8 MiB, and the table follows once it settles.
  const GP::Bat brawl = BrawlBats()[0];
  const GP::Bat smaller = MakeBat(0x80000000, 0, 8 * MiB, CACHED);
  ppc.spr[SPR_DBAT0L] = smaller.lower;
  ppc.spr[SPR_DBAT0U] = smaller.upper;
  mmu.DBATUpdated();
  for (int n = 0; n < 60; ++n)
    Collect();
  ASSERT_TRUE(GP::Active());
  EXPECT_FALSE(mmu.GetTranslatedAddress(0x80900000));

  // Loading a state from before that brings its BATs back, and they translate at once.
  ppc.spr[SPR_DBAT0L] = brawl.lower;
  ppc.spr[SPR_DBAT0U] = brawl.upper;
  mmu.DBATUpdated();
  EXPECT_FALSE(GP::Active());
  EXPECT_EQ(mmu.GetTranslatedAddress(0x80900000), 0x00900000u);
  for (int n = 0; n < 60; ++n)
    Collect();
  ASSERT_TRUE(GP::Active());
  EXPECT_EQ(GP::GetStats().suspensions, 2u);
  EXPECT_EQ(mmu.GetTranslatedAddress(0x80900000), 0x00900000u);
}

TEST_F(GuestPageTableMMU, BatsTheTableCantCoverKeepItSuspended)
{
  auto& system = Core::System::GetInstance();
  auto& ppc = system.GetPPCState();
  auto& mmu = system.GetMMU();
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  Collect();

  // Cached MEM1 in segment 7, which the table doesn't cover.
  const GP::Bat bat = MakeBat(0x70000000, 0, 16 * MiB, CACHED);
  ppc.spr[SPR_DBAT3L] = bat.lower;
  ppc.spr[SPR_DBAT3U] = bat.upper;
  mmu.DBATUpdated();
  for (int n = 0; n < 61; ++n)
    Collect();
  EXPECT_FALSE(GP::Active());
  EXPECT_EQ(GP::GetStats().refused, 1u);
  EXPECT_EQ(mmu.GetTranslatedAddress(0x70001234), 0x00001234u);
  EXPECT_EQ(mmu.GetTranslatedAddress(0x80001234), 0x00001234u);

  // Writes are left to the JIT's marks, so collections mark nothing.
  Rollback::JITDirtyBitmap::Get().Clear();
  Collect();
  EXPECT_FALSE(AnyMarked(0x00000000));

  GP::Disarm(system);
  EXPECT_EQ(ppc.spr[SPR_DBAT3U], bat.upper);
  EXPECT_EQ(ppc.spr[SPR_SDR], 0u);
}

TEST_F(GuestPageTableMMU, AStateLoadMapsPagesAsTheLiveTableHasThem)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  auto& mmu = system.GetMMU();
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  Collect();

  volatile u32* const store = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x80420010);
  const u64 faults = GP::GetStats().c_bit_faults;
  *store = 1;
  ASSERT_TRUE(Changed(0x80420000));

  // A snapshot taken while the page is writable.
  std::vector<u8> state(Table().size() + 64);
  u8* write_pointer = state.data();
  PointerWrap save(&write_pointer, state.size(), PointerWrap::Mode::Write);
  mmu.DoState(save, false);
  ASSERT_TRUE(save.IsWriteMode());

  // Its turn comes: C is cleared and the page is read-only again.
  Collect();
  ASSERT_FALSE(Changed(0x80420000));

  // Loading the snapshot leaves it read-only, so the next store is still recorded.
  u8* read_pointer = state.data();
  PointerWrap load(&read_pointer, state.size(), PointerWrap::Mode::Read);
  mmu.DoState(load, false);
  ASSERT_TRUE(load.IsReadMode());
  *store = 2;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 2);
  EXPECT_TRUE(Changed(0x80420000));
  Collect();
  EXPECT_TRUE(Marked(0x00420000));
}

TEST_F(GuestPageTableMMU, NotRequestedLeavesTheMachineAlone)
{
  auto& system = Core::System::GetInstance();
  GP::SetRequestedForTest(false);
  const u32 dbat0u = system.GetPPCState().spr[SPR_DBAT0U];
  GP::Arm(system);
  EXPECT_FALSE(GP::Active());
  EXPECT_EQ(system.GetPPCState().spr[SPR_SDR], 0u);
  EXPECT_EQ(system.GetPPCState().spr[SPR_DBAT0U], dbat0u);
}

TEST_F(GuestPageTableMMU, FourDataBatsLikeAGameCube)
{
  auto& system = Core::System::GetInstance();
  auto& ppc = system.GetPPCState();
  auto& memory = system.GetMemory();
  HID4(ppc).SBE = 0;
  const auto bats = GameCubeBats();
  for (u32 n = 0; n < bats.size(); ++n)
  {
    ppc.spr[SPR_DBAT0U + 2 * n] = bats[n].upper;
    ppc.spr[SPR_DBAT0L + 2 * n] = bats[n].lower;
  }
  system.GetMMU().DBATUpdated();

  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  EXPECT_EQ(GP::GetStats().pages, 24u * MiB / GP::PAGE_SIZE);
  EXPECT_TRUE(GP::HidesDataBat(0));
  EXPECT_FALSE(GP::HidesDataBat(1));
  EXPECT_EQ(system.GetMMU().GetTranslatedAddress(0x817FF004), 0x017FF004u);
  Collect();
  Rollback::JITDirtyBitmap::Get().Clear();

  const u64 faults = GP::GetStats().c_bit_faults;
  volatile u32* const store = reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + 0x80420010);
  *store = 9;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);
  Collect();
  EXPECT_TRUE(Marked(0x00420000));

  GP::Disarm(system);
  EXPECT_EQ(ppc.spr[SPR_DBAT0U], bats[0].upper);
}

TEST_F(GuestPageTableMMU, GuestPagesSharingAHostPageBecomeWritableTogether)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  GP::Arm(system);
  ASSERT_TRUE(GP::Active());
  Collect();
  Rollback::JITDirtyBitmap::Get().Clear();

  const u32 host = HostPageSize();
  const u32 first = 0x80400000;  // aligned to any host page size
  const u64 faults = GP::GetStats().c_bit_faults;
  *reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + first) = 1;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + 1);
  // The next guest page shares the host page unless host pages are 4 KiB.
  const u32 next = first + GP::PAGE_SIZE;
  *reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + next + 8) = 2;
  EXPECT_EQ(GP::GetStats().c_bit_faults, faults + (host > GP::PAGE_SIZE ? 1 : 2));
  EXPECT_TRUE(Changed(next));
  EXPECT_EQ(system.GetMMU().Read<u32>(next + 8), Common::swap32(2u));

  // They clear together, so the host page turns read-only and the next store faults again.
  Collect();
  for (u32 page = first; page < first + std::max(host, 2 * GP::PAGE_SIZE); page += GP::PAGE_SIZE)
  {
    EXPECT_TRUE(Marked(page & 0x0FFFFFFF)) << std::hex << page;
    EXPECT_FALSE(Changed(page)) << std::hex << page;
  }
  EXPECT_EQ(GP::GetStats().remaps, 0u);
  const u64 before = GP::GetStats().c_bit_faults;
  *reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + next + 8) = 3;
  EXPECT_EQ(GP::GetStats().c_bit_faults, before + 1);
  EXPECT_EQ(system.GetMMU().Read<u32>(next + 8), Common::swap32(3u));

  // A slow store sets C on its own page only, which mustn't make the others writable.
  Collect();
  system.GetMMU().Write<u32>(4, next + 8);
  EXPECT_TRUE(Changed(next));
  EXPECT_FALSE(Changed(first));
  *reinterpret_cast<volatile u32*>(memory.GetLogicalBase() + first) = 5;
  EXPECT_TRUE(Changed(first));
}

TEST_F(GuestPageTableMMU, AHostPageWithOneTrackedGuestPageIsTrackedWhole)
{
  auto& system = Core::System::GetInstance();
  // Track only the first guest page of MEM2.
  GP::Arm(system, [](u32 physical) { return physical == 0x10000000; });
  ASSERT_TRUE(GP::Active());
  const u32 host = HostPageSize();
  EXPECT_EQ(GP::GetStats().pages, host / GP::PAGE_SIZE);
  EXPECT_EQ(GP::GetStats().untracked, (24u + 64u) * MiB / GP::PAGE_SIZE - host / GP::PAGE_SIZE);
}
