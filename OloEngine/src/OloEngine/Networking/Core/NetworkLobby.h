#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Networking/Core/NetworkBindScope.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace OloEngine
{
    // Info about a discoverable LAN lobby.
    struct LobbyInfo
    {
        std::string Name;
        std::string HostAddress;
        u16 HostPort = 0;
        u32 PlayerCount = 0;
        u32 MaxPlayers = 0;
    };

    // Simple LAN lobby manager.
    // CreateLobby hosts a lobby and opens a UDP discovery beacon.
    // FindLobbies sends a discovery probe (to 127.0.0.1 by default, or broadcast
    // to every local subnet) and collects the responses.
    // JoinLobby connects to a discovered lobby.
    //
    // Both sides take an ENetworkBindScope, loopback by default (issue #2007):
    // a loopback beacon answers only probes from this machine, and a loopback
    // FindLobbies probes only 127.0.0.1. That keeps tests and local dev clear of
    // the Windows Firewall prompt. Real LAN discovery passes AllInterfaces on both
    // sides: the beacon then binds 0.0.0.0 and the probe is broadcast to every
    // local subnet.
    class NetworkLobby
    {
      public:
        // Well-known UDP port used for LAN lobby discovery.
        static constexpr u16 kDiscoveryPort = 27099;

        // Compute the directed-broadcast address of a subnet from a host address
        // and its CIDR prefix length (argument and result in host byte order).
        // prefix 0 → 255.255.255.255, prefix 32 → the host address unchanged.
        // Pure helper backing the Windows interface-enumeration path (POSIX reads
        // the interface broadcast address directly); exposed for unit testing.
        [[nodiscard]] static u32 DirectedBroadcast(u32 hostOrderAddr, u8 prefixLen);

        NetworkLobby();
        ~NetworkLobby();

        NetworkLobby(const NetworkLobby&) = delete;
        NetworkLobby& operator=(const NetworkLobby&) = delete;
        NetworkLobby(NetworkLobby&&) = delete;
        NetworkLobby& operator=(NetworkLobby&&) = delete;

        // Host a new lobby and start the discovery beacon on `discoveryPort`, bound
        // to 127.0.0.1 (Loopback) or 0.0.0.0 (AllInterfaces). Real lobbies use the
        // well-known kDiscoveryPort; 0 asks the OS for a free port (tests, so two
        // test processes on one machine never share a beacon), which
        // GetDiscoveryPort then reports.
        void CreateLobby(const std::string& name, u16 port, u32 maxPlayers = 8,
                         ENetworkBindScope scope = ENetworkBindScope::Loopback, u16 discoveryPort = kDiscoveryPort);

        // Stop hosting the current lobby (closes discovery beacon).
        void CloseLobby();

        // Discover lobbies. AllInterfaces broadcasts a probe to `discoveryPort` on
        // every local subnet (LAN discovery); Loopback sends it to 127.0.0.1 only
        // and so finds lobbies hosted on this machine. `discoveryPort` must be a
        // real port (0 is refused with a warning). Waits up to ~500 ms for
        // responses.
        // NOTE: This function blocks. Call from the network thread or a background
        // thread to avoid stalling the main loop.
        void FindLobbies(std::function<void(const std::vector<LobbyInfo>&)> callback,
                         ENetworkBindScope scope = ENetworkBindScope::Loopback,
                         u16 discoveryPort = kDiscoveryPort) const;

        // The IPv4 address (host byte order) the discovery beacon is bound to, as
        // the socket reports it; nullopt when no beacon is open.
        [[nodiscard]] std::optional<u32> GetDiscoveryBindAddress() const;

        // The UDP port the discovery beacon is bound to, as the socket reports it;
        // nullopt when no beacon is open.
        [[nodiscard]] std::optional<u16> GetDiscoveryPort() const;

        // Request to join a discovered lobby.  Returns true if the join
        // request was initiated (actual confirmation is async via server).
        bool JoinLobby(const LobbyInfo& lobby);

        // Leave the lobby we joined.
        void LeaveLobby();

        // Set our ready state in the current lobby.
        void SetReady(bool ready);

        // Poll the discovery beacon for incoming probes and respond.
        // Should be called periodically while hosting (e.g. from the network thread).
        void PollDiscovery();

        // Supply a callback that reports the current player count for discovery
        // responses. Called from PollDiscovery when answering a probe, so it
        // always reflects live state. If unset, responses report 0 players.
        // NetworkManager wires this to the live server/session count.
        void SetPlayerCountProvider(std::function<u32()> provider);

        // Query
        [[nodiscard]] bool IsHosting() const;
        [[nodiscard]] bool IsInLobby() const;
        [[nodiscard]] bool IsReady() const;
        [[nodiscard]] const std::string& GetLobbyName() const;
        [[nodiscard]] u32 GetMaxPlayers() const;
        [[nodiscard]] u16 GetPort() const;

      private:
        bool m_Hosting = false;
        bool m_InLobby = false;
        bool m_Ready = false;
        std::string m_LobbyName;
        u16 m_Port = 0;
        u32 m_MaxPlayers = 0;

        // Reports the live player count for discovery responses (see
        // SetPlayerCountProvider). Empty until wired; treated as 0 when unset.
        std::function<u32()> m_PlayerCountProvider;

        // Platform socket handle for the discovery beacon (INVALID_SOCKET when closed).
        u64 m_DiscoverySocket = UINT64_MAX;
    };
} // namespace OloEngine
