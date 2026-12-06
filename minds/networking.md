# Networking, sign-on and demos

QSS-M speaks NetQuake (protocols 15 / 666 / 999 RMQ) plus FTE protocol
extensions negotiated per client. One server can serve vanilla NQ clients,
QSS-M, FTE and DarkPlaces at once, so almost every write path branches on what
*that* client negotiated.

## Where things are written and parsed

| Stage | Server writes | Client parses |
|---|---|---|
| Connect, serverinfo | `SV_ConnectClient` → `SV_SendServerinfo` (`sv_main.c`) | `CL_ParseServerInfo` (`cl_parse.c`) |
| Extension negotiation | stufftext `cmd pext` → `SV_Pext_f` reads the client's reply | `Cmd_ForwardToServer` (`cmd.c`) answers `cmd pext` with `cmd pext KEY VALUE …` unless `cl_nopext` |
| Prespawn (models, sounds, particles, baselines, statics, signon buffers) | `SV_PumpClientSignon`, staged by `client->sendsignon` (`PRESPAWN_*` in `server.h`) | `CL_ParseServerMessage` |
| `prespawn` / `spawn` / `begin` client commands | `Host_PreSpawn_f`, `Host_Spawn_f`, `Host_Begin_f` (`host_cmd.c`) | sent from `CL_SignonReply` (`cl_main.c`) on each `svc_signonnum` |
| Per-frame entities | `SV_SendClientDatagram` → `SVFTE_WriteEntitiesToClient` (replacement deltas) or `SV_WriteEntitiesToClient` (classic) | `CLFTE_ParseEntitiesUpdate` or `CL_ParseUpdate` |
| Changelevel | `SV_SpawnServer` → `SV_SpawnServer_Load`, which queues `reconnect` via `SV_BeginReconnect` / `SV_ReconnectMessageFor` without waiting, then loads the map | `Host_Reconnect_Sv_f` (`host_cmd.c`) |

Sign-on is ordered: `svc_signonnum` must strictly increase or the client
`Host_Error`s ("Received signon %i when at %i"). The server ignores out-of-order
`prespawn` (`signon_phase`). Sign-on is stop-and-wait over the reliable channel,
so anything that holds back ACKs (min-ping emulation) stalls it —
`SV_SendServerinfo` resets that state for this reason.

## Paths that depend on negotiated extensions

Check `client->protocol_pext1/2` (server side) or `cl.protocol_pext1/2` (client
side) before writing or reading anything below.

- **`PEXT2_REPLACEMENTDELTAS`** — a completely different entity stream. There is
  no `svc_time`; time rides at the head of `svcfte_updateentities`. Stats go
  through `SVFTE_WriteStats` when `PEXT2_PREDINFO` is also set. Updates can be
  split across several unreliable packets, and dropped frames are resent
  (`SVFTE_DroppedFrame`, `SVFTE_Ack`).
- **`PEXT2_PREDINFO`** — adds an input-ack short after the time and a gamedir
  string in serverinfo. Parsers that walk the stream by hand (the demos menu's
  `Parse_DemoInfo`) must mirror this.
- **CSQC entities** — `SVFTE_WriteCSQCEntitiesToClient`, only for clients that
  loaded a matching CSQC.
- Entity numbers above `0x7fff` only exist with replacement deltas.
- DarkPlaces clients never send full serverinfo and misread a `reconnect <map>`
  argument; `SV_ReconnectMessageFor` sends the named form to pext clients only.
- `sv_protocol_pext1/2` can be lowered by server config; when both are 0 the
  negotiation is skipped and re-attempted next map.

When you add a message, decide what a client without the extension receives.
An unknown `svc_*` makes the client `Host_Error` with "Illegible server
message" and drop.

## Demo playback shares the client parser

`CL_GetMessage` (`cl_demo.c`) returns either the next network packet or, during
playback, the next demo block from `CL_GetDemoMessage`. Everything after that
is the same `CL_ParseServerMessage`. Consequences:

- A parser bug is also a demo bug, and a malformed demo is a hostile-server test
  (`Misc/stress/` has a wire-fuzz lane that relies on this).
- Server-only state (`sv.active`, `sv.qcvm`) is absent during playback. Client
  code must not assume a local server just because it's parsing a message.
- Demos record whatever protocol the server negotiated, including FTE deltas, so
  playback exercises the extension paths too.
- Demo blocks are `[int length][3 floats viewangles][message]`; a parse error
  inside one block can be contained and the next length prefix re-syncs.

## WebRTC/ICE and teardown traps

- **Never generate a per-connection DTLS RSA keypair on the server frame**
  (measured 306 ms whole-server freeze per browser offer/probe).
  `ICE_CacheTempCredential` shares one pre-warmed temp identity per process and
  deep-copies it into each ICE state.
- **`Host_ClearMemory` teardown order:** `CL_FreeState()` must run **before**
  `Hunk_FreeToLowMark(host_hunklevel)`. `cl.entities` and
  `cl.static_entities[i].ent` live on the hunk, and `CL_ClearTrailStates()`
  dereferences them (caught under Valgrind).

## Smoke test after touching any of this

Use a throwaway basedir (see [testing.md](testing.md)), `developer 1` so the
`connect timing:` breakdown prints, and `-condebug` for a log. Watch for
`Host_Error`, `Received signon`, `SZ_GetSpace` overflows and stalls.

1. **Local connect:** `+map start`. Reaches `signon 4`, player can move.
2. **Changelevel:** `changelevel e1m1` from the console, then again with
   `-listen 4` and a second client connected. Both clients follow without a
   multi-second freeze.
3. **Reconnect:** `reconnect` on the client; and `map <same map>` on the server
   while a client is connected.
4. **Remote client:** run a dedicated server
   (`-dedicated 4 +map dm3`) and connect a second instance with
   `+connect 127.0.0.1`. Repeat with `cl_nopext 1` on the client to exercise the
   classic, no-extension path.
5. **Demo:** `record test` during step 4, `disconnect`, `playdemo test`. Also
   play one old protocol-15 demo and one recorded against an FTE server.
6. **Multi-map demo:** record across a changelevel; playback must follow the
   map change.

If the change touches FTE interop, repeat steps 4–5 with FTEQW as the server.
See [fte-parity.md](fte-parity.md).
