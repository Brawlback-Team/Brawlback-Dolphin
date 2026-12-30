// Copyright 2026 Brawlback Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <SFML/Network/Socket.hpp>
#include <SFML/Network/UdpSocket.hpp>
#include <gtest/gtest.h>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/StringUtil.h"
#include "Core/Boot/Boot.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/NetplaySettings.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/NetPlayClient.h"
#include "Core/NetPlayServer.h"
#include "Core/SyncIdentifier.h"
#include "DiscIO/Enums.h"
#include "UICommon/GameFile.h"
#include "UICommon/UICommon.h"

namespace
{
using namespace std::chrono_literals;

// Knows about one game, and remembers whether a start was announced and whether it booted.
class FakeUI final : public NetPlay::NetPlayUI
{
public:
  explicit FakeUI(std::shared_ptr<const UICommon::GameFile> game) : m_game(std::move(game)) {}

  bool WaitForStart()
  {
    std::unique_lock lock(m_mutex);
    return m_changed.wait_for(lock, 10s, [this] { return m_started; });
  }
  bool HasBooted() const { return m_booted; }

  void OnMsgStartGame() override
  {
    std::lock_guard lock(m_mutex);
    m_started = true;
    m_changed.notify_all();
  }
  void BootGame(const std::string&, std::unique_ptr<BootSessionData>) override { m_booted = true; }
  std::shared_ptr<const UICommon::GameFile>
  FindGameFile(const NetPlay::SyncIdentifier&, NetPlay::SyncIdentifierComparison* found) override
  {
    if (found)
      *found = NetPlay::SyncIdentifierComparison::SameGame;
    return m_game;
  }

  void StopGame() override {}
  bool IsHosting() const override { return false; }
  void Update() override {}
  void AppendChat(const std::string&) override {}
  void OnMsgChangeGame(const NetPlay::SyncIdentifier&, const std::string&) override {}
  void OnMsgChangeGBARom(int, const NetPlay::GBAConfig&) override {}
  void OnMsgStopGame() override {}
  void OnMsgPowerButton() override {}
  void OnPlayerConnect(const std::string&) override {}
  void OnPlayerDisconnect(const std::string&) override {}
  void OnMinimumPadBufferChanged(u32) override {}
  void OnPlayerPadBufferChanged(u32) override {}
  void OnHostInputAuthorityChanged(bool) override {}
  void OnDesync(u32, const std::string&) override {}
  void OnConnectionLost() override {}
  void OnConnectionError(const std::string&) override {}
  void OnTraversalError(Common::TraversalClient::FailureReason) override {}
  void OnTraversalStateChanged(Common::TraversalClient::State) override {}
  void OnGameStartAborted() override {}
  void OnGolferChanged(bool, const std::string&) override {}
  void OnTtlDetermined(u8) override {}
  bool IsRecording() override { return false; }
  bool IsSpectator() override { return false; }
  std::string FindGBARomPath(const std::array<u8, 20>&, std::string_view, int) override
  {
    return {};
  }
  void ShowGameDigestDialog(const std::string&) override {}
  void SetGameDigestProgress(int, int) override {}
  void SetGameDigestResult(int, const std::string&) override {}
  void AbortGameDigest() override {}
  void OnIndexAdded(bool, std::string) override {}
  void OnIndexRefreshFailed(std::string) override {}
  void ShowChunkedProgressDialog(const std::string&, u64, std::span<const int>) override {}
  void HideChunkedProgressDialog() override {}
  void SetChunkedProgress(int, u64) override {}
  void SetHostWiiSyncData(std::vector<u64>, std::string) override {}

private:
  std::shared_ptr<const UICommon::GameFile> m_game;
  std::mutex m_mutex;
  std::condition_variable m_changed;
  bool m_started = false;
  bool m_booted = false;
};

u16 FindFreePort()
{
  sf::UdpSocket socket;
  EXPECT_EQ(socket.bind(sf::Socket::AnyPort), sf::Socket::Status::Done);
  return socket.getLocalPort();
}

// Just enough of a disc header to be recognized as a US GameCube game.
std::string MakeGameCubeDisc()
{
  std::string disc(0x10000, '\0');
  disc.replace(0, 6, "GTSE01");
  disc.replace(0x1c, 4, "\xC2\x33\x9F\x3D");
  disc[0x45b] = 1;
  return disc;
}

class NetPlaySaveSyncTest : public testing::TestWithParam<ExpansionInterface::EXIDeviceType>
{
protected:
  NetPlaySaveSyncTest() : m_user_directory(File::CreateTempDir())
  {
    UICommon::SetUserDirectory(m_user_directory);
    UICommon::Init();
  }
  ~NetPlaySaveSyncTest() override
  {
    UICommon::Shutdown();
    File::DeleteDirRecursively(m_user_directory);
  }

  std::string m_user_directory;
};

class MemoryCardPathTest : public testing::Test
{
protected:
  MemoryCardPathTest() : m_user_directory(File::CreateTempDir())
  {
    UICommon::SetUserDirectory(m_user_directory);
    UICommon::Init();
  }
  ~MemoryCardPathTest() override
  {
    UICommon::Shutdown();
    File::DeleteDirRecursively(m_user_directory);
  }

  // Sets the card up the way a managed launch does, and returns the file name a disc would load.
  std::string LoadedCard(const std::string& name, DiscIO::Region region)
  {
    const std::string path = m_user_directory + "/" + name;
    Config::SetCurrent(Config::MAIN_MEMCARD_A_PATH, path);
    Config::SetCurrent(Config::MAIN_MEMCARD_A_PATH_OVERRIDE, path);
    return PathToFileName(Config::GetMemcardPath(ExpansionInterface::Slot::A, region));
  }
  void MakeCard(const std::string& name)
  {
    ASSERT_TRUE(File::WriteStringToFile(m_user_directory + "/" + name, "card"));
  }

  std::string m_user_directory;
};
}  // namespace

TEST_F(MemoryCardPathTest, UsesTheNamedCardWhenItExists)
{
  MakeCard("card.raw");
  MakeCard("card.USA.raw");
  MakeCard("card.JPN.raw");
  EXPECT_EQ(LoadedCard("card.raw", DiscIO::Region::NTSC_U), "card.raw");
  EXPECT_EQ(LoadedCard("card.USA.raw", DiscIO::Region::NTSC_U), "card.USA.raw");
  EXPECT_EQ(LoadedCard("card.JPN.raw", DiscIO::Region::NTSC_J), "card.JPN.raw");
}

TEST_F(MemoryCardPathTest, LooksForTheRegionWhenTheNamedCardIsMissing)
{
  EXPECT_EQ(LoadedCard("card.raw", DiscIO::Region::NTSC_U), "card.USA.raw");
  EXPECT_EQ(LoadedCard("card.USA.raw", DiscIO::Region::NTSC_J), "card.JAP.raw");
}

TEST_F(MemoryCardPathTest, LeavesOrdinaryDolphinCardsAlone)
{
  MakeCard("card.raw");
  Config::SetCurrent(Config::MAIN_MEMCARD_A_PATH, m_user_directory + "/card.raw");
  EXPECT_EQ(
      PathToFileName(Config::GetMemcardPath(ExpansionInterface::Slot::A, DiscIO::Region::NTSC_U)),
      "card.USA.raw");
}

TEST_P(NetPlaySaveSyncTest, GuestStartsGameCubeGameWithMemoryCard)
{
  Config::SetCurrent(Config::MAIN_SLOT_A, GetParam());
  Config::SetCurrent(Config::NETPLAY_SAVEDATA_LOAD, true);

  const std::string disc_path = m_user_directory + "/game.iso";
  ASSERT_TRUE(File::WriteStringToFile(disc_path, MakeGameCubeDisc()));
  const auto game = std::make_shared<const UICommon::GameFile>(disc_path);
  ASSERT_TRUE(game->IsValid());
  ASSERT_EQ(game->GetPlatform(), DiscIO::Platform::GameCubeDisc);

  FakeUI host_ui(game);
  FakeUI guest_ui(game);
  const u16 port = FindFreePort();
  NetPlay::NetPlayServer server(port, false, &host_ui, NetPlay::NetTraversalConfig{});
  ASSERT_TRUE(server.is_connected);
  NetPlay::NetPlayClient host("127.0.0.1", port, &host_ui, "Host", NetPlay::NetTraversalConfig{});
  ASSERT_TRUE(host.IsConnected());
  NetPlay::NetPlayClient guest("127.0.0.1", port, &guest_ui, "Guest",
                               NetPlay::NetTraversalConfig{});
  ASSERT_TRUE(guest.IsConnected());

  server.ChangeGame(game->GetSyncIdentifier(), "Game");
  ASSERT_TRUE(server.RequestStartGame());
  ASSERT_TRUE(guest_ui.WaitForStart());

  EXPECT_TRUE(guest.StartGame(disc_path));
  EXPECT_TRUE(guest_ui.HasBooted());
  guest.StopGame();
}

INSTANTIATE_TEST_SUITE_P(MemoryCards, NetPlaySaveSyncTest,
                         testing::Values(ExpansionInterface::EXIDeviceType::MemoryCard,
                                         ExpansionInterface::EXIDeviceType::MemoryCardFolder));
