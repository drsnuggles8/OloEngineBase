#pragma once

#include "OloEngine/Core/Base.h"

#include <optional>
#include <string_view>

namespace OloEngine
{
    // Which local interfaces a listening socket accepts traffic on (issue #2007).
    //
    // Loopback is the default for every listener in the engine: the server, the P2P
    // mesh and the LAN lobby beacon. Windows Firewall asks "allow access?" the first
    // time an executable path listens on a non-loopback address, and every worktree,
    // test binary and editor build is a new path. A loopback listener never asks.
    //
    // AllInterfaces is opt-in, for a server or lobby that real remote players must
    // reach: OloServer's `--bind any` / `bind: any`, the editor's Network panel
    // "LAN" checkbox, or an explicit argument from code. Every listener logs the
    // scope it bound, so a loopback-only server is never a silent surprise.
    enum class ENetworkBindScope : u8
    {
        Loopback,     // 127.0.0.1 only: tests, local dev, same-machine clients
        AllInterfaces // 0.0.0.0 / :: — reachable from the LAN and beyond
    };

    // The IPv4 address a socket of this scope binds, in host byte order.
    [[nodiscard]] constexpr u32 NetworkBindAddressIPv4(ENetworkBindScope scope)
    {
        return scope == ENetworkBindScope::AllInterfaces ? 0u : 0x7F000001u; // INADDR_ANY / INADDR_LOOPBACK
    }

    // For log lines: says both the address and what it means.
    [[nodiscard]] constexpr const char* NetworkBindScopeDescription(ENetworkBindScope scope)
    {
        return scope == ENetworkBindScope::AllInterfaces ? "all interfaces (reachable from other machines)"
                                                         : "127.0.0.1 only (loopback; same-machine clients only)";
    }

    // The config / command-line spelling: "loopback" or "any".
    [[nodiscard]] constexpr const char* NetworkBindScopeName(ENetworkBindScope scope)
    {
        return scope == ENetworkBindScope::AllInterfaces ? "any" : "loopback";
    }

    // Parses "loopback" or "any" (also "all"); anything else is nullopt.
    [[nodiscard]] constexpr std::optional<ENetworkBindScope> ParseNetworkBindScope(std::string_view text)
    {
        if (text == "loopback")
        {
            return ENetworkBindScope::Loopback;
        }
        if (text == "any" || text == "all")
        {
            return ENetworkBindScope::AllInterfaces;
        }
        return std::nullopt;
    }
} // namespace OloEngine
