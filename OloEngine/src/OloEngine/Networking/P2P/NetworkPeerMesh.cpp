#include "OloEnginePCH.h"
#include "NetworkPeerMesh.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Debug/Profiler.h"
#include "OloEngine/Networking/Core/NetworkMessage.h"
#include "OloEngine/Networking/Transport/NetworkServer.h" // MakeListenAddress
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Threading/UniqueLock.h"

#include <steam/isteamnetworkingutils.h>

namespace OloEngine
{
    NetworkPeerMesh::NetworkPeerMesh() = default;

    NetworkPeerMesh::~NetworkPeerMesh()
    {
        bool inSession = false;
        {
            TUniqueLock<FMutex> lock(m_Mutex);
            inSession = m_InSession;
        }

        if (inSession)
        {
            LeaveSession();
        }
        else
        {
            CloseTransport();
        }
    }

    void NetworkPeerMesh::CreateSession(u32 localPeerID)
    {
        OLO_PROFILE_FUNCTION();

        TUniqueLock<FMutex> lock(m_Mutex);

        m_LocalPeerID = localPeerID;
        m_HostPeerID = localPeerID;
        m_InSession = true;

        PeerInfo self;
        self.PeerID = localPeerID;
        self.IsHost = true;
        m_Peers[localPeerID] = self;

        OLO_CORE_INFO("[NetworkPeerMesh] Created session, local peer {} is host", localPeerID);
    }

    void NetworkPeerMesh::JoinSession(u32 localPeerID, const std::string& hostAddress, u16 hostPort)
    {
        OLO_PROFILE_FUNCTION();

        TUniqueLock<FMutex> lock(m_Mutex);

        m_LocalPeerID = localPeerID;
        m_InSession = true;
        m_HostAddress = hostAddress;
        m_HostPort = hostPort;

        PeerInfo self;
        self.PeerID = localPeerID;
        self.IsHost = false;
        m_Peers[localPeerID] = self;

        m_HostPeerID = 0; // Will be learned during connection handshake

        OLO_CORE_INFO("[NetworkPeerMesh] Joining session at {}:{}", hostAddress, hostPort);
    }

    void NetworkPeerMesh::LeaveSession()
    {
        OLO_PROFILE_FUNCTION();

        CloseTransport();

        {
            TUniqueLock<FMutex> lock(m_Mutex);
            m_Peers.clear();
            m_InSession = false;
            m_LocalPeerID = 0;
            m_HostPeerID = 0;
        }

        OLO_CORE_INFO("[NetworkPeerMesh] Left session");
    }

    u32 NetworkPeerMesh::GetLocalPeerID() const
    {
        OLO_PROFILE_FUNCTION();
        TUniqueLock<FMutex> lock(m_Mutex);
        return m_LocalPeerID;
    }

    std::unordered_map<u32, PeerInfo> NetworkPeerMesh::GetPeers() const
    {
        OLO_PROFILE_FUNCTION();
        TUniqueLock<FMutex> lock(m_Mutex);
        return m_Peers;
    }

    bool NetworkPeerMesh::IsHost() const
    {
        OLO_PROFILE_FUNCTION();
        TUniqueLock<FMutex> lock(m_Mutex);
        return m_InSession && m_LocalPeerID == m_HostPeerID;
    }

    bool NetworkPeerMesh::IsInSession() const
    {
        OLO_PROFILE_FUNCTION();
        TUniqueLock<FMutex> lock(m_Mutex);
        return m_InSession;
    }

    // ── GNS Transport ────────────────────────────────────────────────

    void NetworkPeerMesh::AddPeer(u32 peerID, const std::string& address, u16 port)
    {
        OLO_PROFILE_FUNCTION();

        TUniqueLock<FMutex> lock(m_Mutex);
        if (m_Peers.find(peerID) == m_Peers.end())
        {
            PeerInfo info;
            info.PeerID = peerID;
            info.Address = address;
            info.Port = port;
            m_Peers[peerID] = info;
        }
    }

    bool NetworkPeerMesh::StartListening(u16 port, ENetworkBindScope scope)
    {
        OLO_PROFILE_FUNCTION();

        TUniqueLock<FMutex> lock(m_Mutex);

        // Clean up existing transport handles before creating new ones
        if (m_Interface)
        {
            if (m_PollGroup != k_HSteamNetPollGroup_Invalid)
            {
                m_Interface->DestroyPollGroup(m_PollGroup);
                m_PollGroup = k_HSteamNetPollGroup_Invalid;
            }
            if (m_ListenSocket != k_HSteamListenSocket_Invalid)
            {
                m_Interface->CloseListenSocket(m_ListenSocket);
                m_ListenSocket = k_HSteamListenSocket_Invalid;
            }
        }

        m_Interface = SteamNetworkingSockets();
        if (!m_Interface)
        {
            OLO_CORE_WARN("[NetworkPeerMesh] GNS not available — transport disabled");
            return false;
        }

        const SteamNetworkingIPAddr addr = MakeListenAddress(scope, port);

        m_ListenSocket = m_Interface->CreateListenSocketIP(addr, 0, nullptr);
        if (m_ListenSocket == k_HSteamListenSocket_Invalid)
        {
            OLO_CORE_ERROR("[NetworkPeerMesh] Failed to listen on port {} ({})", port, NetworkBindScopeDescription(scope));
            return false;
        }

        m_PollGroup = m_Interface->CreatePollGroup();
        if (m_PollGroup == k_HSteamNetPollGroup_Invalid)
        {
            m_Interface->CloseListenSocket(m_ListenSocket);
            m_ListenSocket = k_HSteamListenSocket_Invalid;
            OLO_CORE_ERROR("[NetworkPeerMesh] Failed to create poll group");
            return false;
        }

        OLO_CORE_INFO("[NetworkPeerMesh] Listening for peers on port {}, bound to {}", port,
                      NetworkBindScopeDescription(scope));
        return true;
    }

    std::optional<SteamNetworkingIPAddr> NetworkPeerMesh::GetListenAddress() const
    {
        TUniqueLock<FMutex> lock(m_Mutex);
        if (!m_Interface || m_ListenSocket == k_HSteamListenSocket_Invalid)
        {
            return std::nullopt;
        }
        SteamNetworkingIPAddr addr;
        if (!m_Interface->GetListenSocketAddress(m_ListenSocket, &addr))
        {
            return std::nullopt;
        }
        return addr;
    }

    bool NetworkPeerMesh::ConnectToPeer(u32 peerID, const std::string& address, u16 port)
    {
        OLO_PROFILE_FUNCTION();

        TUniqueLock<FMutex> lock(m_Mutex);

        if (!m_Interface)
        {
            m_Interface = SteamNetworkingSockets();
        }
        if (!m_Interface)
        {
            OLO_CORE_WARN("[NetworkPeerMesh] GNS not available — cannot connect to peer {}", peerID);
            return false;
        }

        // Ensure a poll group exists for receiving messages
        if (m_PollGroup == k_HSteamNetPollGroup_Invalid)
        {
            m_PollGroup = m_Interface->CreatePollGroup();
            if (m_PollGroup == k_HSteamNetPollGroup_Invalid)
            {
                return false;
            }
        }

        SteamNetworkingIPAddr peerAddr;
        peerAddr.Clear();
        if (!peerAddr.ParseString(address.c_str()))
        {
            OLO_CORE_ERROR("[NetworkPeerMesh] Invalid address for peer {}: {}", peerID, address);
            return false;
        }
        peerAddr.m_port = port;

        HSteamNetConnection conn = m_Interface->ConnectByIPAddress(peerAddr, 0, nullptr);
        if (conn == k_HSteamNetConnection_Invalid)
        {
            OLO_CORE_ERROR("[NetworkPeerMesh] Failed to connect to peer {} at {}:{}", peerID, address, port);
            return false;
        }

        if (!m_Interface->SetConnectionPollGroup(conn, m_PollGroup))
        {
            OLO_CORE_ERROR("[NetworkPeerMesh] Failed to assign connection to poll group for peer {}", peerID);
            m_Interface->CloseConnection(conn, 0, nullptr, false);
            return false;
        }

        m_PeerConnections[peerID] = conn;
        m_ConnectionToPeer[conn] = peerID;

        // Ensure peer is in the topology
        if (m_Peers.find(peerID) == m_Peers.end())
        {
            PeerInfo info;
            info.PeerID = peerID;
            info.Address = address;
            info.Port = port;
            m_Peers[peerID] = info;
        }

        OLO_CORE_INFO("[NetworkPeerMesh] Connecting to peer {} at {}:{}", peerID, address, port);
        return true;
    }

    void NetworkPeerMesh::PollMessages()
    {
        OLO_PROFILE_FUNCTION();

        // Collect messages under lock, dispatch without lock to avoid deadlock
        // if callbacks call back into the mesh (e.g., SendToPeer).
        struct ReceivedMessage
        {
            u32 SenderPeerID = 0;
            ENetworkMessageType Type = ENetworkMessageType::None;
            std::vector<u8> Payload;
        };
        std::vector<ReceivedMessage> pendingMessages;
        PeerMessageCallback callbackCopy;

        {
            TUniqueLock<FMutex> lock(m_Mutex);

            if (!m_Interface || m_PollGroup == k_HSteamNetPollGroup_Invalid)
            {
                return;
            }

            callbackCopy = m_MessageCallback;

            ISteamNetworkingMessage* pIncomingMsg = nullptr;
            i32 numMsgs = m_Interface->ReceiveMessagesOnPollGroup(m_PollGroup, &pIncomingMsg, 1);
            while (numMsgs > 0)
            {
                if (u32 const msgSize = pIncomingMsg->m_cbSize; msgSize >= NetworkMessageHeader::kSerializedSize)
                {
                    auto const* rawData = static_cast<const u8*>(pIncomingMsg->m_pData);
                    FMemoryReader reader(rawData, static_cast<i64>(msgSize));
                    reader.ArIsNetArchive = true;

                    NetworkMessageHeader header;
                    reader << header.Type;
                    reader << header.Size;
                    reader << header.Flags;
                    reader << header.Version;

                    if (!reader.IsError())
                    {
                        u32 const payloadOffset = static_cast<u32>(reader.Tell());
                        const u8* payload = rawData + payloadOffset;
                        u32 const payloadSize = msgSize - payloadOffset;

                        u32 senderPeerID = 0;
                        if (auto connectionIter = m_ConnectionToPeer.find(pIncomingMsg->m_conn); connectionIter != m_ConnectionToPeer.end())
                        {
                            senderPeerID = connectionIter->second;
                        }

                        ReceivedMessage msg;
                        msg.SenderPeerID = senderPeerID;
                        msg.Type = header.Type;
                        msg.Payload.assign(payload, payload + payloadSize);
                        pendingMessages.push_back(std::move(msg));
                    }
                }

                pIncomingMsg->Release();
                numMsgs = m_Interface->ReceiveMessagesOnPollGroup(m_PollGroup, &pIncomingMsg, 1);
            }
        }

        // Dispatch outside the lock
        if (callbackCopy)
        {
            for (auto const& msg : pendingMessages)
            {
                callbackCopy(msg.SenderPeerID, msg.Type, msg.Payload.data(), static_cast<u32>(msg.Payload.size()));
            }
        }
    }

    void NetworkPeerMesh::SendToPeer(u32 peerID, ENetworkMessageType type, const u8* data, u32 size, i32 sendFlags)
    {
        OLO_PROFILE_FUNCTION();

        TUniqueLock<FMutex> lock(m_Mutex);

        if (m_Peers.find(peerID) == m_Peers.end())
        {
            OLO_CORE_WARN("[NetworkPeerMesh] Peer {} not found", peerID);
            return;
        }

        auto connIt = m_PeerConnections.find(peerID);
        if (connIt == m_PeerConnections.end() || !m_Interface)
        {
            OLO_CORE_WARN("[NetworkPeerMesh] No transport connection to peer {}", peerID);
            return;
        }

        // Build framed message: NetworkMessageHeader + payload
        std::vector<u8> buffer;
        FMemoryWriter writer(buffer);
        writer.ArIsNetArchive = true;

        NetworkMessageHeader header;
        header.Type = type;
        header.Size = size;
        writer << header.Type;
        writer << header.Size;
        writer << header.Flags;
        writer << header.Version;

        if (data && size > 0)
        {
            buffer.insert(buffer.end(), data, data + size);
        }

        EResult const result = m_Interface->SendMessageToConnection(
            connIt->second, buffer.data(), static_cast<u32>(buffer.size()), sendFlags, nullptr);
        if (result != k_EResultOK)
        {
            OLO_CORE_WARN("[NetworkPeerMesh] SendToPeer: failed to send to peer {} (result {})", peerID,
                          static_cast<int>(result));
        }
    }

    void NetworkPeerMesh::BroadcastToPeers(ENetworkMessageType type, const u8* data, u32 size, i32 sendFlags)
    {
        OLO_PROFILE_FUNCTION();

        // Collect peer IDs under lock, then send without lock to avoid deadlock
        // (SendToPeer also acquires the mutex).
        std::vector<u32> peerIDs;
        {
            TUniqueLock<FMutex> lock(m_Mutex);
            peerIDs.reserve(m_Peers.size());
            for (auto const& [peerID, info] : m_Peers)
            {
                if (peerID != m_LocalPeerID)
                {
                    peerIDs.push_back(peerID);
                }
            }
        }
        for (u32 peerID : peerIDs)
        {
            SendToPeer(peerID, type, data, size, sendFlags);
        }
    }

    void NetworkPeerMesh::SetMessageCallback(PeerMessageCallback callback)
    {
        OLO_PROFILE_FUNCTION();
        TUniqueLock<FMutex> lock(m_Mutex);
        m_MessageCallback = std::move(callback);
    }

    void NetworkPeerMesh::OnConnectionStatusChanged(SteamNetConnectionStatusChangedCallback_t* pInfo)
    {
        OLO_PROFILE_FUNCTION();

        bool needsHostMigration = false;

        {
            TUniqueLock<FMutex> lock(m_Mutex);

            // Only handle connections belonging to our listen socket or already tracked
            if (pInfo->m_info.m_hListenSocket != k_HSteamListenSocket_Invalid &&
                pInfo->m_info.m_hListenSocket != m_ListenSocket)
            {
                return;
            }
            if (pInfo->m_info.m_hListenSocket == k_HSteamListenSocket_Invalid &&
                m_ConnectionToPeer.find(pInfo->m_hConn) == m_ConnectionToPeer.end() &&
                m_PeerConnections.empty())
            {
                return;
            }

            switch (pInfo->m_info.m_eState)
            {
                case k_ESteamNetworkingConnectionState_Connecting:
                {
                    // Accept incoming connections on our listen socket (host mode)
                    if (m_Interface && m_ListenSocket != k_HSteamListenSocket_Invalid &&
                        pInfo->m_info.m_hListenSocket == m_ListenSocket)
                    {
                        if (m_Interface->AcceptConnection(pInfo->m_hConn) != k_EResultOK)
                        {
                            m_Interface->CloseConnection(pInfo->m_hConn, 0, nullptr, false);
                            OLO_CORE_WARN("[NetworkPeerMesh] Failed to accept peer connection");
                            break;
                        }
                        if (!m_Interface->SetConnectionPollGroup(pInfo->m_hConn, m_PollGroup))
                        {
                            m_Interface->CloseConnection(pInfo->m_hConn, 0, nullptr, false);
                            OLO_CORE_WARN("[NetworkPeerMesh] Failed to assign connection to poll group");
                            break;
                        }
                        OLO_CORE_INFO("[NetworkPeerMesh] Peer connecting (handle {})", pInfo->m_hConn);
                    }
                    break;
                }

                case k_ESteamNetworkingConnectionState_Connected:
                {
                    OLO_CORE_INFO("[NetworkPeerMesh] Peer connection established (handle {})", pInfo->m_hConn);
                    break;
                }

                case k_ESteamNetworkingConnectionState_ClosedByPeer:
                case k_ESteamNetworkingConnectionState_ProblemDetectedLocally:
                {
                    if (auto connIter = m_ConnectionToPeer.find(pInfo->m_hConn); connIter != m_ConnectionToPeer.end())
                    {
                        u32 const peerID = connIter->second;
                        OLO_CORE_INFO("[NetworkPeerMesh] Peer {} disconnected: {}", peerID, pInfo->m_info.m_szEndDebug);
                        if (peerID == m_HostPeerID)
                        {
                            needsHostMigration = true;
                        }
                        m_Peers.erase(peerID);
                        m_PeerConnections.erase(peerID);
                        m_ConnectionToPeer.erase(connIter);
                    }
                    if (m_Interface)
                    {
                        m_Interface->CloseConnection(pInfo->m_hConn, 0, nullptr, false);
                    }
                    break;
                }

                default:
                    break;
            }
        } // lock released

        if (needsHostMigration)
        {
            PerformHostMigration();
        }
    }

    // ── Host Migration ───────────────────────────────────────────────

    void NetworkPeerMesh::PerformHostMigration()
    {
        OLO_PROFILE_FUNCTION();

        TUniqueLock<FMutex> lock(m_Mutex);

        if (m_Peers.empty())
        {
            return;
        }

        // Find the lowest peer ID as the new host
        u32 newHostID = UINT32_MAX;
        for (auto const& [peerID, info] : m_Peers)
        {
            if (peerID < newHostID)
            {
                newHostID = peerID;
            }
        }

        // Update host status
        for (auto& [peerID, info] : m_Peers)
        {
            info.IsHost = (peerID == newHostID);
        }

        m_HostPeerID = newHostID;
        OLO_CORE_INFO("[NetworkPeerMesh] Host migrated to peer {}", newHostID);
    }

    u32 NetworkPeerMesh::GetHostPeerID() const
    {
        OLO_PROFILE_FUNCTION();
        TUniqueLock<FMutex> lock(m_Mutex);
        return m_HostPeerID;
    }

    // ── Internal ─────────────────────────────────────────────────────

    void NetworkPeerMesh::CloseTransport()
    {
        OLO_PROFILE_FUNCTION();
        TUniqueLock<FMutex> lock(m_Mutex);

        if (m_Interface)
        {
            for (auto const& [peerID, conn] : m_PeerConnections)
            {
                m_Interface->CloseConnection(conn, 0, "Leaving session", false);
            }

            if (m_PollGroup != k_HSteamNetPollGroup_Invalid)
            {
                m_Interface->DestroyPollGroup(m_PollGroup);
                m_PollGroup = k_HSteamNetPollGroup_Invalid;
            }

            if (m_ListenSocket != k_HSteamListenSocket_Invalid)
            {
                m_Interface->CloseListenSocket(m_ListenSocket);
                m_ListenSocket = k_HSteamListenSocket_Invalid;
            }
        }

        m_PeerConnections.clear();
        m_ConnectionToPeer.clear();
        m_Interface = nullptr;
    }
} // namespace OloEngine
