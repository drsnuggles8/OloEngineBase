#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Networking/Core/NetworkSession.h"
#include "OloEngine/Networking/Core/NetworkLobby.h"

#include <atomic>
#include <chrono>
#include <thread>

using namespace OloEngine;

// ============================================================================
// NetworkSession Tests
// ============================================================================

TEST(NetworkSession, CreateSetsModelAndState)
{
    NetworkSession session;
    ASSERT_TRUE(session.Create(ENetworkModel::ClientServerAuthoritative, "TestGame"));

    EXPECT_EQ(session.GetModel(), ENetworkModel::ClientServerAuthoritative);
    EXPECT_EQ(session.GetState(), ESessionState::Lobby);
    EXPECT_EQ(session.GetSessionName(), "TestGame");
    EXPECT_EQ(session.GetPlayerCount(), 0u);
}

TEST(NetworkSession, ResetClearsEverything)
{
    NetworkSession session;
    ASSERT_TRUE(session.Create(ENetworkModel::Lockstep, "MySession"));
    session.AddPlayer(1, "Alice", true);
    session.Reset();

    EXPECT_EQ(session.GetModel(), ENetworkModel::None);
    EXPECT_EQ(session.GetState(), ESessionState::None);
    EXPECT_TRUE(session.GetSessionName().empty());
    EXPECT_EQ(session.GetPlayerCount(), 0u);
}

TEST(NetworkSession, TransitionToChangesState)
{
    NetworkSession session;
    ASSERT_TRUE(session.Create(ENetworkModel::PeerToPeer, "P2PGame"));
    EXPECT_EQ(session.GetState(), ESessionState::Lobby);

    session.TransitionTo(ESessionState::Loading);
    EXPECT_EQ(session.GetState(), ESessionState::Loading);

    session.TransitionTo(ESessionState::InGame);
    EXPECT_EQ(session.GetState(), ESessionState::InGame);

    session.TransitionTo(ESessionState::PostGame);
    EXPECT_EQ(session.GetState(), ESessionState::PostGame);
}

TEST(NetworkSession, AddRemovePlayer)
{
    NetworkSession session;
    ASSERT_TRUE(session.Create(ENetworkModel::TurnBased, "TurnGame"));

    session.AddPlayer(1, "Host", true);
    session.AddPlayer(2, "Client");

    EXPECT_EQ(session.GetPlayerCount(), 2u);

    auto const& players = session.GetPlayers();
    EXPECT_TRUE(players.at(1).IsHost);
    EXPECT_FALSE(players.at(2).IsHost);
    EXPECT_EQ(players.at(1).Name, "Host");
    EXPECT_EQ(players.at(2).Name, "Client");

    session.RemovePlayer(2);
    EXPECT_EQ(session.GetPlayerCount(), 1u);
}

TEST(NetworkSession, AreAllPlayersReady)
{
    NetworkSession session;
    ASSERT_TRUE(session.Create(ENetworkModel::ClientServerAuthoritative, "ReadyTest"));

    // Empty session — not ready
    EXPECT_FALSE(session.AreAllPlayersReady());

    session.AddPlayer(1, "Alice");
    session.AddPlayer(2, "Bob");

    // No one ready
    EXPECT_FALSE(session.AreAllPlayersReady());

    // Partial ready
    session.SetPlayerReady(1, true);
    EXPECT_FALSE(session.AreAllPlayersReady());

    // All ready
    session.SetPlayerReady(2, true);
    EXPECT_TRUE(session.AreAllPlayersReady());

    // Unready one
    session.SetPlayerReady(1, false);
    EXPECT_FALSE(session.AreAllPlayersReady());
}

TEST(NetworkSession, SessionLifecycle)
{
    NetworkSession session;
    ASSERT_TRUE(session.Create(ENetworkModel::ClientServerAuthoritative, "Lifecycle"));
    session.AddPlayer(1, "Host", true);
    session.AddPlayer(2, "Player");
    session.SetPlayerReady(1, true);
    session.SetPlayerReady(2, true);

    EXPECT_TRUE(session.AreAllPlayersReady());

    session.TransitionTo(ESessionState::Loading);
    EXPECT_EQ(session.GetState(), ESessionState::Loading);

    session.TransitionTo(ESessionState::InGame);
    EXPECT_EQ(session.GetState(), ESessionState::InGame);

    session.TransitionTo(ESessionState::PostGame);
    EXPECT_EQ(session.GetState(), ESessionState::PostGame);

    // Players can leave in post-game
    session.RemovePlayer(2);
    EXPECT_EQ(session.GetPlayerCount(), 1u);
}

// ============================================================================
// NetworkLobby Tests
// ============================================================================

TEST(NetworkLobby, CreateLobby)
{
    NetworkLobby lobby;
    lobby.CreateLobby("My Lobby", 27015, 4);

    EXPECT_TRUE(lobby.IsHosting());
    EXPECT_TRUE(lobby.IsInLobby());
    EXPECT_FALSE(lobby.IsReady());
    EXPECT_EQ(lobby.GetLobbyName(), "My Lobby");
    EXPECT_EQ(lobby.GetPort(), 27015);
    EXPECT_EQ(lobby.GetMaxPlayers(), 4u);
}

TEST(NetworkLobby, CloseLobby)
{
    NetworkLobby lobby;
    lobby.CreateLobby("ToClose", 27015);
    lobby.CloseLobby();

    EXPECT_FALSE(lobby.IsHosting());
    EXPECT_FALSE(lobby.IsInLobby());
    EXPECT_TRUE(lobby.GetLobbyName().empty());
}

TEST(NetworkLobby, JoinLobbyFailsIfAlreadyInLobby)
{
    NetworkLobby lobby;
    lobby.CreateLobby("Already In", 27015);

    LobbyInfo info{ .Name = "Other", .HostAddress = "127.0.0.1", .HostPort = 27016 };

    EXPECT_FALSE(lobby.JoinLobby(info));
}

TEST(NetworkLobby, JoinLobbySucceeds)
{
    NetworkLobby lobby;

    LobbyInfo info;
    info.Name = "RemoteLobby";
    info.HostAddress = "192.168.1.10";
    info.HostPort = 27020;
    info.MaxPlayers = 6;

    EXPECT_TRUE(lobby.JoinLobby(info));
    EXPECT_TRUE(lobby.IsInLobby());
    EXPECT_FALSE(lobby.IsHosting());
    EXPECT_EQ(lobby.GetLobbyName(), "RemoteLobby");
    EXPECT_EQ(lobby.GetPort(), 27020);
    EXPECT_EQ(lobby.GetMaxPlayers(), 6u);
}

TEST(NetworkLobby, LeaveLobby)
{
    NetworkLobby lobby;
    LobbyInfo info;
    info.Name = "ToLeave";
    info.HostPort = 27015;
    lobby.JoinLobby(info);
    lobby.LeaveLobby();

    EXPECT_FALSE(lobby.IsInLobby());
    EXPECT_FALSE(lobby.IsHosting());
    EXPECT_TRUE(lobby.GetLobbyName().empty());
}

TEST(NetworkLobby, ReadyState)
{
    NetworkLobby lobby;
    lobby.CreateLobby("Ready Test", 27015);

    EXPECT_FALSE(lobby.IsReady());
    lobby.SetReady(true);
    EXPECT_TRUE(lobby.IsReady());
    lobby.SetReady(false);
    EXPECT_FALSE(lobby.IsReady());
}

TEST(NetworkLobby, FindLobbiesReturnsEmptyWhenNoHosts)
{
    // Probe a port nobody listens on: one the OS just handed out and took back.
    // The well-known port could have a beacon from another test process on this
    // machine (another worktree's run) answering.
    u16 freePort = 0;
    {
        NetworkLobby probeTarget;
        probeTarget.CreateLobby("Closed", 27015, 4, ENetworkBindScope::Loopback, 0);
        ASSERT_TRUE(probeTarget.GetDiscoveryPort().has_value());
        freePort = *probeTarget.GetDiscoveryPort();
    }

    NetworkLobby lobby;
    bool called = false;
    lobby.FindLobbies(
        [&](const std::vector<LobbyInfo>& results)
        {
            called = true;
            EXPECT_TRUE(results.empty());
        },
        ENetworkBindScope::Loopback, freePort);
    EXPECT_TRUE(called);
}

// Issue #2007: the beacon binds 127.0.0.1 unless the host asks for all
// interfaces, so a test run never raises the Windows Firewall prompt.
TEST(NetworkLobby, BeaconBindsLoopbackByDefault)
{
    // Every argument defaulted, so the well-known port: SO_REUSEADDR lets it share
    // the port with another process, and this test reads only the bound address.
    NetworkLobby lobby;
    lobby.CreateLobby("Loopback Beacon", 27015, 4);

    const auto bound = lobby.GetDiscoveryBindAddress();
    ASSERT_TRUE(bound.has_value()) << "the discovery beacon did not open";
    EXPECT_EQ(*bound, 0x7F000001u) << "the discovery beacon is not on 127.0.0.1";
    EXPECT_EQ(lobby.GetDiscoveryPort(), NetworkLobby::kDiscoveryPort);

    lobby.CloseLobby();
    EXPECT_FALSE(lobby.GetDiscoveryBindAddress().has_value());
}

// The loopback discovery path end to end: a probe to 127.0.0.1 reaches a
// loopback beacon on this machine and its answer comes back. LAN discovery (the
// AllInterfaces broadcast) is not run here: binding all interfaces is what raises
// the firewall prompt on a new test binary.
TEST(NetworkLobby, LoopbackDiscoveryFindsLocalLobby)
{
    NetworkLobby host;
    host.CreateLobby("Same Machine", 27031, 6, ENetworkBindScope::Loopback, 0);
    const auto discoveryPort = host.GetDiscoveryPort();
    ASSERT_TRUE(discoveryPort.has_value());

    std::vector<LobbyInfo> found;
    std::atomic<bool> done = false;
    std::thread finder(
        [&]
        {
            NetworkLobby client;
            client.FindLobbies(
                [&](const std::vector<LobbyInfo>& results)
                { found = results; },
                ENetworkBindScope::Loopback, *discoveryPort);
            done.store(true);
        });

    // The host answers probes only when polled; FindLobbies waits ~500 ms.
    while (!done.load())
    {
        host.PollDiscovery();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    finder.join();

    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].Name, "Same Machine");
    EXPECT_EQ(found[0].HostAddress, "127.0.0.1");
    EXPECT_EQ(found[0].HostPort, 27031);
    EXPECT_EQ(found[0].MaxPlayers, 6u);
}

TEST(NetworkLobby, FindLobbiesNullCallbackDoesNotCrash)
{
    NetworkLobby lobby;
    // Should not crash with nullptr callback
    lobby.FindLobbies(nullptr);
}

TEST(NetworkLobby, DiscoveryPortConstant)
{
    // Verify the well-known discovery port is set
    EXPECT_EQ(OloEngine::NetworkLobby::kDiscoveryPort, 27099);
}

TEST(NetworkLobby, PollDiscoveryWithoutHostingIsNoOp)
{
    NetworkLobby lobby;
    // Not hosting — should not crash
    lobby.PollDiscovery();
}

TEST(NetworkLobby, CreateLobbyAndPollDiscoveryDoesNotCrash)
{
    NetworkLobby lobby;
    lobby.CreateLobby("Test", 27015, 4);
    // In unit tests, the discovery socket may fail to open.
    // PollDiscovery should handle this gracefully.
    lobby.PollDiscovery();
    lobby.CloseLobby();
}

TEST(NetworkLobby, CloseLobbyClosesDiscoverySocket)
{
    NetworkLobby lobby;
    lobby.CreateLobby("Test", 27015);
    lobby.CloseLobby();
    // After closing, PollDiscovery should be a no-op
    lobby.PollDiscovery();
    EXPECT_FALSE(lobby.IsHosting());
}

// ── Directed-broadcast math (Windows interface-enumeration path) ─────────────
//
// Host byte order throughout. Verifies the CIDR-prefix → subnet-broadcast
// computation used to fan LAN-discovery probes across every local subnet.

TEST(NetworkLobby, DirectedBroadcastClass24)
{
    // 192.168.1.10/24 → 192.168.1.255
    const u32 addr = (192u << 24) | (168u << 16) | (1u << 8) | 10u;
    const u32 expected = (192u << 24) | (168u << 16) | (1u << 8) | 255u;
    EXPECT_EQ(NetworkLobby::DirectedBroadcast(addr, 24), expected);
}

TEST(NetworkLobby, DirectedBroadcastClass16)
{
    // 10.5.3.7/16 → 10.5.255.255
    const u32 addr = (10u << 24) | (5u << 16) | (3u << 8) | 7u;
    const u32 expected = (10u << 24) | (5u << 16) | (255u << 8) | 255u;
    EXPECT_EQ(NetworkLobby::DirectedBroadcast(addr, 16), expected);
}

TEST(NetworkLobby, DirectedBroadcastPrefix0IsLimitedBroadcast)
{
    // /0 → all-ones, regardless of the host bits (no UB from a 32-bit shift)
    EXPECT_EQ(NetworkLobby::DirectedBroadcast(0x0A000001u, 0), 0xFFFFFFFFu);
}

TEST(NetworkLobby, DirectedBroadcastPrefix32IsHostItself)
{
    // /32 → the host address unchanged
    const u32 addr = (172u << 24) | (16u << 16) | (0u << 8) | 42u;
    EXPECT_EQ(NetworkLobby::DirectedBroadcast(addr, 32), addr);
}

TEST(NetworkLobby, DirectedBroadcastPrefixAbove32ClampsTo32)
{
    // Defensive clamp: an out-of-range prefix behaves as /32, not UB.
    const u32 addr = 0xC0A80105u; // 192.168.1.5
    EXPECT_EQ(NetworkLobby::DirectedBroadcast(addr, 40), addr);
}

TEST(NetworkLobby, DirectedBroadcastClass25)
{
    // 192.168.1.130/25 → 192.168.1.255 (upper half of the /24)
    const u32 addr = (192u << 24) | (168u << 16) | (1u << 8) | 130u;
    const u32 expected = (192u << 24) | (168u << 16) | (1u << 8) | 255u;
    EXPECT_EQ(NetworkLobby::DirectedBroadcast(addr, 25), expected);
}

// ── Player-count provider ────────────────────────────────────────────────────

TEST(NetworkLobby, PlayerCountProviderDoesNotCrashWhenSet)
{
    NetworkLobby lobby;
    u32 fakeCount = 3;
    lobby.SetPlayerCountProvider([&fakeCount]()
                                 { return fakeCount; });

    // Provider is consulted from PollDiscovery when answering a probe; exercising
    // the host path with a provider set must not crash even if the discovery
    // socket failed to open (sandboxed CI) or no probe arrives.
    lobby.CreateLobby("Provider Test", 27015, 8);
    lobby.PollDiscovery();
    fakeCount = 5;
    lobby.PollDiscovery();
    lobby.CloseLobby();
    SUCCEED();
}

TEST(NetworkLobby, PlayerCountProviderCanBeCleared)
{
    NetworkLobby lobby;
    lobby.SetPlayerCountProvider([]()
                                 { return 7u; });
    lobby.SetPlayerCountProvider(nullptr); // back to reporting 0
    lobby.CreateLobby("Cleared", 27015);
    lobby.PollDiscovery();
    lobby.CloseLobby();
    SUCCEED();
}
