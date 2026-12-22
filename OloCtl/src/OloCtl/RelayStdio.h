#pragma once

// `oloctl relay`: the MCP stdio transport around a RelaySession.

#include "OloCtl/CliRunner.h"
#include "OloCtl/RelaySession.h"

#include <iosfwd>
#include <optional>

namespace OloCtl
{
    // Turn `oloctl relay ...` into options. Returns an exit code when there is
    // nothing to run: help was printed, or the command line is wrong.
    [[nodiscard]] std::optional<int> ParseRelayCommand(const ParsedCommandLine& command, RelayOptions& outOptions,
                                                       std::ostream& out, std::ostream& err);

    // Serve newline-delimited JSON-RPC from `in` to `out` until `in` ends. Nothing
    // but protocol messages is ever written to `out`. Calls run concurrently, so a
    // cancellation reaches the editor while the call it names is running.
    [[nodiscard]] int RunRelay(const RelayOptions& options, IEditorTransport& transport, std::istream& in,
                               std::ostream& out);
} // namespace OloCtl
