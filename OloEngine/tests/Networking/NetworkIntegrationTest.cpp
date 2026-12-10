#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Networking/Core/NetworkManager.h"
#include "OloEngine/Networking/Core/NetworkMessage.h"
#include "OloEngine/Networking/Transport/NetworkServer.h"
#include "OloEngine/Networking/Transport/NetworkClient.h"
#include "OloEngine/Networking/P2P/NetworkPeerMesh.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#include <chrono>
#include <thread>
#include <atomic>

using namespace OloEngine;

// Helper: poll until a predicate is true, or timeout
static bool WaitUntil(std::function<bool()> predicate, i32 timeoutMs = 3000)
{
    auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!predicate())
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

class NetworkIntegrationTest : public ::testing::Test
{
  protected:
    // Where the port search starts, not the port used. CTest runs every TEST_F in
    // its own process and runs those processes in PARALLEL, so a single fixed port
    // has several of these tests binding the same socket at once. The failure is not
    // a bind error — one process wins the bind and serves everybody, so another
    // test's client connects to a server that test does not own and simply never
    // sees its reply (observed here as PingPongBuiltin's `gotPong` staying false).
    // Invisible when the binary is run normally, where the tests are sequential.
    //
    // Starts one above NetworkLobby::kDiscoveryPort (27099): the lobby suite's
    // beacon binds that UDP port in a parallel process, and a GNS server sharing
    // it could receive the other suite's datagrams.
    static constexpr u16 kPortSearchBase = 27100;

    // The port this test actually bound; set by StartServer().
    u16 m_Port = 0;

    void SetUp() override
    {
        ASSERT_TRUE(NetworkManager::Init());
    }

    // Start the server on the first free port at or after kPortSearchBase.
    [[nodiscard]] bool StartServer()
    {
        for (u16 port = kPortSearchBase; port < kPortSearchBase + 64; ++port)
        {
            if (NetworkManager::StartServer(port))
            {
                m_Port = port;
                return true;
            }
        }
        return false;
    }

    void TearDown() override
    {
        NetworkManager::Shutdown();
        // Brief pause to let the OS release the socket
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
};

TEST_F(NetworkIntegrationTest, ServerStartStop)
{
    EXPECT_TRUE(StartServer());
    EXPECT_TRUE(NetworkManager::IsServer());

    NetworkManager::StopServer();
    EXPECT_FALSE(NetworkManager::IsServer());
}

// ── Bind scope (issue #2007) ────────────────────────────────────────────────
//
// Every listener binds 127.0.0.1 unless asked for all interfaces, so a test run
// from a new path never raises the Windows Firewall prompt. The all-interfaces
// path is checked on the address it would bind, not by binding it: binding it here
// is exactly what raises the prompt on a fresh test binary.

TEST_F(NetworkIntegrationTest, ServerBindsLoopbackByDefault)
{
    ASSERT_TRUE(StartServer());
    auto const* server = NetworkManager::GetServer();
    ASSERT_NE(server, nullptr);
    EXPECT_EQ(server->GetBindScope(), ENetworkBindScope::Loopback);

    const auto bound = server->GetListenAddress();
    ASSERT_TRUE(bound.has_value());
    EXPECT_EQ(bound->GetIPv4(), 0x7F000001u) << "the listen socket is not on 127.0.0.1";
    EXPECT_TRUE(bound->IsLocalHost());
    EXPECT_EQ(bound->m_port, m_Port);
}

TEST_F(NetworkIntegrationTest, PeerMeshListensOnLoopbackByDefault)
{
    NetworkPeerMesh mesh;
    bool listening = false;
    u16 port = 0;
    for (port = kPortSearchBase; port < kPortSearchBase + 64 && !listening; ++port)
    {
        listening = mesh.StartListening(port);
    }
    ASSERT_TRUE(listening);

    const auto bound = mesh.GetListenAddress();
    ASSERT_TRUE(bound.has_value());
    EXPECT_EQ(bound->GetIPv4(), 0x7F000001u) << "the peer listen socket is not on 127.0.0.1";
    mesh.LeaveSession();
}

TEST(NetworkBindScope, ListenAddressPerScope)
{
    const SteamNetworkingIPAddr loopback = MakeListenAddress(ENetworkBindScope::Loopback, 4321);
    EXPECT_EQ(loopback.GetIPv4(), 0x7F000001u);
    EXPECT_EQ(loopback.m_port, 4321);

    // The cleared address is GNS's "::": every IPv4 and IPv6 interface.
    const SteamNetworkingIPAddr any = MakeListenAddress(ENetworkBindScope::AllInterfaces, 4321);
    EXPECT_TRUE(any.IsIPv6AllZeros());
    EXPECT_EQ(any.m_port, 4321);
}

TEST(NetworkBindScope, NamesAndAddresses)
{
    EXPECT_EQ(NetworkBindAddressIPv4(ENetworkBindScope::Loopback), 0x7F000001u);
    EXPECT_EQ(NetworkBindAddressIPv4(ENetworkBindScope::AllInterfaces), 0u);
    EXPECT_EQ(ParseNetworkBindScope("loopback"), ENetworkBindScope::Loopback);
    EXPECT_EQ(ParseNetworkBindScope("any"), ENetworkBindScope::AllInterfaces);
    EXPECT_EQ(ParseNetworkBindScope("all"), ENetworkBindScope::AllInterfaces);
    EXPECT_FALSE(ParseNetworkBindScope("0.0.0.0").has_value());
    EXPECT_FALSE(ParseNetworkBindScope("").has_value());
    // The written name parses back to the same scope (ServerConfig YAML round trip).
    EXPECT_EQ(ParseNetworkBindScope(NetworkBindScopeName(ENetworkBindScope::AllInterfaces)),
              ENetworkBindScope::AllInterfaces);
    EXPECT_EQ(ParseNetworkBindScope(NetworkBindScopeName(ENetworkBindScope::Loopback)), ENetworkBindScope::Loopback);
}

TEST_F(NetworkIntegrationTest, ClientConnectDisconnect)
{
    ASSERT_TRUE(StartServer());

    ASSERT_TRUE(NetworkManager::Connect("127.0.0.1", m_Port));
    EXPECT_TRUE(NetworkManager::IsClient());

    // Wait for GNS callback to establish the connection
    bool connected = WaitUntil([]
                               { return NetworkManager::IsConnected(); });
    EXPECT_TRUE(connected) << "Client failed to connect within timeout";

    NetworkManager::Disconnect();
    EXPECT_FALSE(NetworkManager::IsConnected());

    NetworkManager::StopServer();
}

TEST_F(NetworkIntegrationTest, ServerTracksConnectedClient)
{
    ASSERT_TRUE(StartServer());
    ASSERT_TRUE(NetworkManager::Connect("127.0.0.1", m_Port));
    ASSERT_TRUE(WaitUntil([]
                          { return NetworkManager::IsConnected(); }));

    auto const* server = NetworkManager::GetServer();
    ASSERT_NE(server, nullptr);

    // Server should see at least 1 connection
    bool hasClient = WaitUntil(
        [server]
        {
            bool found = false;
            server->ForEachConnection([&](HSteamNetConnection, const NetworkConnection& conn)
                                      {
                if (conn.GetState() == EConnectionState::Connected)
                {
                    found = true;
                } });
            return found;
        });
    EXPECT_TRUE(hasClient) << "Server did not register the client connection";

    NetworkManager::Disconnect();
    NetworkManager::StopServer();
}

TEST_F(NetworkIntegrationTest, ClientToServerMessage)
{
    ASSERT_TRUE(StartServer());
    ASSERT_TRUE(NetworkManager::Connect("127.0.0.1", m_Port));
    ASSERT_TRUE(WaitUntil([]
                          { return NetworkManager::IsConnected(); }));

    // Register handler on the server for a user-defined message
    std::atomic<bool> received{ false };
    u32 receivedValue = 0;

    NetworkManager::GetServerDispatcher().RegisterHandler(
        ENetworkMessageType::UserMessage,
        [&](u32 /*sender*/, const u8* data, u32 size)
        {
            if (size >= sizeof(u32))
            {
                std::memcpy(&receivedValue, data, sizeof(u32));
            }
            received.store(true, std::memory_order_release);
        });

    // Client sends a message with a u32 payload
    u32 payload = 12345;
    auto* client = NetworkManager::GetClient();
    ASSERT_NE(client, nullptr);
    client->SendMessage(ENetworkMessageType::UserMessage, reinterpret_cast<const u8*>(&payload), sizeof(payload),
                        k_nSteamNetworkingSend_Reliable);

    // Wait briefly for network delivery, then poll server messages
    bool gotIt = WaitUntil(
        [&]
        {
            NetworkManager::GetServer()->PollMessages();
            return received.load(std::memory_order_acquire);
        });

    EXPECT_TRUE(gotIt) << "Server did not receive client message within timeout";
    EXPECT_EQ(receivedValue, 12345u);

    NetworkManager::Disconnect();
    NetworkManager::StopServer();
}

TEST_F(NetworkIntegrationTest, ServerToClientMessage)
{
    ASSERT_TRUE(StartServer());
    ASSERT_TRUE(NetworkManager::Connect("127.0.0.1", m_Port));
    ASSERT_TRUE(WaitUntil([]
                          { return NetworkManager::IsConnected(); }));

    // Wait for server to see the connected client
    auto* server = NetworkManager::GetServer();
    ASSERT_NE(server, nullptr);
    ASSERT_TRUE(WaitUntil(
        [server]
        {
            bool found = false;
            server->ForEachConnection([&](HSteamNetConnection, const NetworkConnection& conn)
                                      {
                if (conn.GetState() == EConnectionState::Connected)
                {
                    found = true;
                } });
            return found;
        }));

    // Register handler on the client
    std::atomic<bool> received{ false };
    u32 receivedValue = 0;

    NetworkManager::GetClientDispatcher().RegisterHandler(
        ENetworkMessageType::UserMessage,
        [&](u32 /*sender*/, const u8* data, u32 size)
        {
            if (size >= sizeof(u32))
            {
                std::memcpy(&receivedValue, data, sizeof(u32));
            }
            received.store(true, std::memory_order_release);
        });

    // Server broadcasts a message
    u32 payload = 99999;
    server->BroadcastMessage(ENetworkMessageType::UserMessage, reinterpret_cast<const u8*>(&payload), sizeof(payload),
                             k_nSteamNetworkingSend_Reliable);

    // Poll client messages
    auto* client = NetworkManager::GetClient();
    bool gotIt = WaitUntil(
        [&]
        {
            client->PollMessages();
            return received.load(std::memory_order_acquire);
        });

    EXPECT_TRUE(gotIt) << "Client did not receive server message within timeout";
    EXPECT_EQ(receivedValue, 99999u);

    NetworkManager::Disconnect();
    NetworkManager::StopServer();
}

TEST_F(NetworkIntegrationTest, PingPongBuiltin)
{
    ASSERT_TRUE(StartServer());
    ASSERT_TRUE(NetworkManager::Connect("127.0.0.1", m_Port));
    ASSERT_TRUE(WaitUntil([]
                          { return NetworkManager::IsConnected(); }));

    // Register a Pong handler on the client — server should reply with Pong when it receives Ping
    std::atomic<bool> pongReceived{ false };

    NetworkManager::GetClientDispatcher().RegisterHandler(
        ENetworkMessageType::Pong,
        [&](u32, const u8*, u32)
        { pongReceived.store(true, std::memory_order_release); });

    // Client sends a Ping message to the server
    auto* client = NetworkManager::GetClient();
    ASSERT_NE(client, nullptr);
    client->SendMessage(ENetworkMessageType::Ping, nullptr, 0, k_nSteamNetworkingSend_Reliable);

    // Poll both sides to process the Ping and Pong
    auto* server = NetworkManager::GetServer();
    bool gotPong = WaitUntil(
        [&]
        {
            server->PollMessages();
            client->PollMessages();
            return pongReceived.load(std::memory_order_acquire);
        });

    EXPECT_TRUE(gotPong) << "Client did not receive Pong reply within timeout";

    NetworkManager::Disconnect();
    NetworkManager::StopServer();
}

TEST_F(NetworkIntegrationTest, StatsTrackSentAndReceived)
{
    ASSERT_TRUE(StartServer());
    ASSERT_TRUE(NetworkManager::Connect("127.0.0.1", m_Port));
    ASSERT_TRUE(WaitUntil([]
                          { return NetworkManager::IsConnected(); }));

    auto* client = NetworkManager::GetClient();
    auto* server = NetworkManager::GetServer();
    ASSERT_NE(client, nullptr);
    ASSERT_NE(server, nullptr);

    // Wait for server to see connected client
    ASSERT_TRUE(WaitUntil(
        [server]
        {
            bool found = false;
            server->ForEachConnection([&](HSteamNetConnection, const NetworkConnection& conn)
                                      {
                if (conn.GetState() == EConnectionState::Connected)
                {
                    found = true;
                } });
            return found;
        }));

    // Send a message from client
    u32 payload = 42;
    client->SendMessage(ENetworkMessageType::UserMessage, reinterpret_cast<const u8*>(&payload), sizeof(payload),
                        k_nSteamNetworkingSend_Reliable);

    // Client stats should reflect the send
    auto const& clientStats = client->GetStats();
    EXPECT_GE(clientStats.TotalMessagesSent, 1u);
    EXPECT_GT(clientStats.TotalBytesSent, 0u);

    // Poll server and check receive stats
    WaitUntil(
        [&]
        {
            server->PollMessages();
            return server->GetStats().TotalMessagesReceived > 0;
        });

    auto const& serverStats = server->GetStats();
    EXPECT_GE(serverStats.TotalMessagesReceived, 1u);
    EXPECT_GT(serverStats.TotalBytesReceived, 0u);

    NetworkManager::Disconnect();
    NetworkManager::StopServer();
}

// Regression guard for the FACADE half of the live-scene-swap contract.
//
// ServerReplicationDriver::ResetForSceneSwap has its own driver-level test in
// ServerAuthoritativeLoopTest; this one proves NetworkManager actually calls it.
// Every host swaps the runtime scene through SetActiveScene — the dedicated
// server's `reload`, the editor's Stop-then-Play, OloRuntime — and without the
// wiring the driver kept delta baselines and snapshot history describing entities
// from the scene that was just destroyed. That is precisely the failure mode this
// whole issue exists to close: working code with no call site and no test to notice.
TEST_F(NetworkIntegrationTest, SwappingTheActiveSceneRebuildsServerReplicationState)
{
    constexpr f32 kTickDt = 1.0f / 20.0f; // one replication tick per call at 20 Hz

    ASSERT_TRUE(StartServer());

    auto sceneA = CreateScope<Scene>();
    NetworkManager::SetActiveScene(sceneA.get());

    for (i32 frame = 0; frame < 5; ++frame)
    {
        NetworkManager::Tick(kTickDt);
    }

    const u32 historyInA = NetworkManager::GetSnapshotBuffer().Size();
    const u32 tickInA = NetworkManager::GetCurrentTick();
    ASSERT_GT(historyInA, 1u) << "no replication history was built; the test proves nothing";

    // Swap via nullptr, the way the editor's Stop-then-Play does it — a pointer
    // comparison inside Tick would never observe this, because Tick early-outs
    // while the scene is null.
    auto sceneB = CreateScope<Scene>();
    NetworkManager::SetActiveScene(nullptr);
    NetworkManager::SetActiveScene(sceneB.get());

    NetworkManager::Tick(kTickDt);

    // One tick after the swap can only hold its own snapshot; anything more means
    // the history from the destroyed scene survived.
    EXPECT_LT(NetworkManager::GetSnapshotBuffer().Size(), historyInA)
        << "the driver kept snapshot history describing the destroyed scene";

    // The tick clock is connection-derived, not scene-derived, and must not restart:
    // a client rejects any snapshot not newer than the last it applied.
    EXPECT_GE(NetworkManager::GetCurrentTick(), tickInA) << "the swap rewound the tick clock";

    NetworkManager::StopServer();
    NetworkManager::SetActiveScene(nullptr);
}

// The client half of the same swap contract.
//
// Tick re-attaches the client driver only when the scene pointer differs from the
// one it last bound. The dispatcher handlers capture that pointer BY VALUE, so if a
// swap is missed the handlers go on dereferencing a Scene that has been destroyed —
// a use-after-free with no error of its own, not merely stale state.
//
// The dangerous case is a new Scene landing at the address the old one just vacated,
// which no pointer comparison can distinguish. Rather than depend on the allocator
// reusing a block, this rebinds the SAME scene pointer after a trip through nullptr:
// that is precisely the branch address reuse would take, made deterministic.
TEST_F(NetworkIntegrationTest, RebindingTheSameSceneAddressStillReattachesTheClient)
{
    constexpr f32 kTickDt = 1.0f / 20.0f;

    ASSERT_TRUE(StartServer());
    ASSERT_TRUE(NetworkManager::Connect("127.0.0.1", m_Port));
    ASSERT_TRUE(WaitUntil([]
                          { return NetworkManager::IsConnected(); }));

    auto scene = CreateScope<Scene>();
    NetworkManager::SetActiveScene(scene.get());
    NetworkManager::Tick(kTickDt);

    const u32 afterFirstBind = NetworkManager::GetClientDriver().GetAttachGeneration();
    ASSERT_GT(afterFirstBind, 0u) << "the client driver never attached to the first scene";

    // Stand in for "old scene destroyed, new scene allocated at the same address".
    NetworkManager::SetActiveScene(nullptr);
    NetworkManager::SetActiveScene(scene.get());
    NetworkManager::Tick(kTickDt);

    EXPECT_GT(NetworkManager::GetClientDriver().GetAttachGeneration(), afterFirstBind)
        << "the client driver was not re-attached after the swap; had the scene really been "
           "destroyed, its dispatcher handlers would now be holding freed memory";

    NetworkManager::Disconnect();
    NetworkManager::StopServer();
    NetworkManager::SetActiveScene(nullptr);
}
