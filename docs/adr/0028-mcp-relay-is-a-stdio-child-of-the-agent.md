# The MCP relay is a stdio child process of the agent, not a second listener

Issue [#2160](https://github.com/drsnuggles8/OloEngineBase/issues/2160): when the editor restarts,
its port and bearer token change, and an agent registered against the old pair is dead until
someone registers it again. The issue asks for a small local relay with one fixed address that
finds the running editor, forwards calls, and says clearly when there is none.

## Decision

The relay is `oloctl relay`: a process the agent starts as a **stdio** MCP server. The fixed
address is the command line, not a port:

```bash
claude mcp add oloeditor -- <path>/oloctl relay
```

It reads JSON-RPC on stdin, finds an editor through the discovery files the editor already writes,
and forwards each call over the editor's existing HTTP endpoint with that editor's own token.

### Where it runs

One relay per agent session, as a child of that session, running as the same user. It exits when
the agent closes its stdin. It opens no socket for listening. It lives in `OloCtl/`, which links
neither OloEngine nor OloEditor, because that is where the client half of this protocol already is.

### How it finds an editor

It reads `oloengine-mcp-<port>.json` in the user's temp directory (and `OLO_MCP_DISCOVERY_FILE`
when set), once a second and again before a call that has no editor. A file is a claim, not proof:
a killed editor leaves its file behind. So the relay sends an authenticated `ping` before it counts
an editor as running. The editor now also writes its process id and working directory there.

### Which editor, when there are several

1. `--port` or `--discovery-file` pins one editor.
2. Otherwise the relay prefers **its own checkout**. Claude Code starts a stdio server in the
   session's directory (checked on 2026-12-22, Claude Code 2.1.355), and the discovery file names
   the editor's. If exactly one editor runs from that checkout, it is used.
3. Outside any engine checkout, a single running editor is used.
4. Everything else is a question, not a guess: the call fails, nothing runs, the answer lists the
   editors, and the caller picks with `olo_relay_select_editor`. This includes the case where only
   *another* checkout's editor runs: a worker must not write into a sibling's scene.

Once attached, the relay stays with that editor. When it goes away, only its **restart** is taken:
an editor from the same working directory (a different port is fine) that was not already running
beside it. Any other editor needs a selection.

### What the agent sees

| situation | answer to a tool call |
|---|---|
| no editor | error `[olo-relay:no-editor]` |
| the attached editor is gone | error `[olo-relay:editor-restarting]`; the same call works once it is back |
| several candidates, or only a foreign one | error `[olo-relay:choose-editor]` with the list |
| the editor refuses the token in its discovery file | error `[olo-relay:token-rejected]` |
| the connection broke while the call ran | error `[olo-relay:call-interrupted]`: it may or may not have taken effect |
| first call after an attach or a restart | the result, plus one text block naming the editor |

**A call is sent again only when the editor cannot have run it**: the connection was refused, or
the editor answered 401 or 404 (unknown session), which it does before dispatch. A connection lost
later is never retried, because the call may be a write.

`tools/list` keeps the last list an editor gave while that editor is away, so the agent's tools do
not vanish during a restart. A list that changed is announced with `list_changed`.

## Why this does not weaken ADR 0008

[ADR 0008](0008-no-mcp-endpoint-in-cooked-builds.md) names the properties the editor's endpoint is
safe because of. With the relay in place:

| property | with the relay |
|---|---|
| binds 127.0.0.1 only | unchanged; the relay binds nothing and refuses a discovery file whose URL is not loopback |
| off by default, started by the user | unchanged; the relay never starts an editor or its server |
| every request carries a per-start bearer token | unchanged; the relay reads the current token for each attach. It never stores, logs or prints it, and it is no longer copied into the agent's configuration file or a command line, where the direct registration puts it |
| `Origin` is validated | unchanged; the relay has no HTTP surface for a browser to reach |
| read-only by default, consent for writes | unchanged and enforced by the editor. The relay cannot assert consent, and a restarted editor starts with writes off again |

Nothing moves into `OloEngine/`, `OloRuntime` or `OloServer`, so ADR 0008's decision stands as
written.

**Who can read the token.** The discovery file is what holds it. On Windows the temp directory
belongs to the user. On POSIX it may be the shared `/tmp`, so the editor now creates the file with
mode 0600 and the relay ignores a file another user owns (that user could otherwise point an agent
at their own server).

## Rejected

- **A daemon on a fixed port.** It needs a secret of its own that outlives editor restarts, stored
  in the agent's configuration: a long-lived credential in front of the per-start one, readable
  wherever that file is. Without one, every local process gets every editor. It also needs someone
  to start it, and one daemon serving every session cannot know which checkout a caller is in.
- **A fixed port and a persistent token in the editor.** Two editors cannot share the port, the
  per-start token is a stated property, and a stopped editor still gives "connection refused"
  instead of an answer.
- **`mcp-remote` or another generic bridge.** It takes one URL and one header, both of which are
  what changes.

## Consequences

- An agent needs one registration, once. The `run-oloengine` driver's `attach` makes it.
- The relay speaks the `2025-*` handshake era on both sides, like the editor
  ([mcp-protocol-eras.md](../agent-rules/mcp-protocol-eras.md)); it answers `server/discover` with
  "method not found" itself, so a modern client falls back as it does today.
- Write consent does not survive a restart. An unattended session that writes still has to launch
  its editor with `OLO_MCP_ALLOW_WRITES=1`.
