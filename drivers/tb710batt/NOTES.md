# tb710batt: GLINK battery channel (+ optional `adsp_apps` / GPR for AudioReach)

Status: **v1.0.0.3 — built/linked here, not deployed. Battery path restored to the v1.0.0.1
single-channel behaviour; the second GLINK channel is now opt-in and off by default.**

## The v1.0.0.1 regression (real hardware) and its cause

The first two-channel build opened `adsp_apps` **inside the battery handshake**, at `t=0`, i.e.
immediately after `VERSION_ACK` and 200 ms before the battery channel's own `OPEN`. Device log:

```
GLINK: sent OPEN adsp_apps lcid=2
GLINK: rx OPEN_ACK lcid=2
GLINK: sent OPEN PMIC_RTR_ADSP_APPS lcid=1
GLINK: rx OPEN_ACK lcid=1
GLINK: initial handshake did not complete; will keep retrying
```

Both `OPEN`s were acknowledged, then the ADSP transmitted **nothing else, ever** — no
`remote OPEN` for either channel — so both channels stayed at `OpenAcked=1, RemoteOpen=0,
Ready=0` and the battery went blank.

The loads on the two channels are not symmetric, and the ADSP is the xprt owner:

* `PMIC_RTR_ADSP_APPS` is a **passively opened** channel. The ADSP announces it with its own
  `OPEN` right after the VERSION handshake; the AP is expected to `OPEN_ACK` it and then send
  its own `OPEN`. Both reference implementations (this repo's
  `oneplus-open-windows/.../glink_core.c`, and `woa-audio/ref/QcomAudio-src/src/qcom_aud_hw.c`,
  which runs five channels on this SoC) only ever send the PMIC `OPEN` *after* that
  announcement. QcomAudio spells the rule out: *"respond with local OPEN only AFTER ADSP
  announces the remote channel, and NEVER send GLINK_CMD_SIGNALS on them (sending SIGNALS on a
  half-open channel stalls ADSP)."*
* `adsp_apps` is **actively opened** by the AP, and opening it makes the ADSP bring its whole
  AudioReach/APM client up synchronously (QcomAudio waits 2 s after the open before talking to
  the APM, and this driver did the same in `GprSelfTest`).

So the v1.0.0.1 build put an `adsp_apps` OPEN into the ADSP's rx path at the exact moment it
was finishing the handshake and announcing its passive channels, and interleaved the battery
channel's `OPEN` into that same per-client bring-up. The ADSP acked both frames, then stopped
announcing: one channel's client bring-up was holding the ADSP glink work item, and the ACK we
had already sent left `PMIC_RTR` half-open on the ADSP side, which nothing in that state can
unblock. One `OPEN` too early takes down **both** channels, not just the audio one.

Ruled out while diagnosing (see the trace in v1.0.0.3):

* **(b) RX-intent advertisement is not a precondition.** The ADSP acked both `OPEN`s before a
  single `INTENT` was advertised, and QcomAudio advertises local intents only once *both* sides
  of a channel are open, so intents cannot be what gates the ADSP's `OPEN`.
* **(c) No RX frame-layout/advance bug.** The parser was re-checked frame by frame against
  QcomAudio: `OPEN` advances `8 + align8(nlen)`, `INTENT` advances `8 + 8*count`, `TX_DATA[_CONT]`
  advances `16 + align8(chunk)`, and the ring tail is published as
  `descriptor[2] = pos` after every drained frame — identical. A desynced cursor would also
  have mangled the two `OPEN_ACK`s, and those arrived with the correct `lcid` while our own TX
  was interleaved.

## v1.0.0.3: what changed

1. **Battery first, unconditionally.** `GlinkHandshake()` now touches only
   `PMIC_RTR_ADSP_APPS` — same `VERSION`, same 200 ms stagger, same `OPEN`, same intent
   advertisement on `OPEN_ACK`, same `RX_INTENT_REQ`, same `TX_DATA` shape. With the audio gate
   closed the driver emits **no frames at all** for the second channel, i.e. exactly the
   v1.0.0.1-single-channel wire traffic.
2. **The audio channel is opt-in**: `Parameters\EnableAdspApps` (REG_DWORD, **default 0**). It is
   opened by `GlinkAdspTick()` from the worker loop, only after `PMIC_RTR` reports `Ready`, at
   most one attempt per 3 s poll and at most `ADSP_OPEN_MAX_ATTEMPTS` (30) per boot. It can no
   longer race — or block — the battery channel. A refusal ends with one explicit log line and
   the battery keeps running.
3. **Reference-ordered `adsp_apps` open**: our `OPEN` goes out first (this channel is the active
   one), the ADSP answers with `OPEN_ACK` and its own `OPEN`; local intents for `adsp_apps` are
   advertised only once both sides are open (PMIC keeps its old "advertise on `OPEN_ACK`" rule,
   for byte-identical behaviour).
4. **Bounded diagnostics** (`Parameters\RxTrace`, default 1): one `GLINK: rx cmd=…` line per
   received frame, ≤ 200 lines per boot, plus ≤ 20 malformed/rejected-frame lines and ≤ 20
   battery-handshake retry lines. Everything is capped so a chatty or desynced ADSP cannot push
   the battery samples out of the 16 KB log ring.
5. Version string bumped to `TB710BATT v1.0.0.3 started` (+ a `cfg:` line); `tb710batt.inf`
   `DriverVer` bumped to `1.0.0.3` to match.

Battery semantics, the 3 s poll, the polling thread and the battery-class callbacks are
unchanged. GPR/bridge code (`GprOnPacket`, `GprSendAndWait`, `\Device\TB710ADSP`, both IOCTLs)
is unchanged, except that the self test now needs the audio gate on.

## Registry knobs (service key, not created by the INF)

```
reg add "HKLM\SYSTEM\CurrentControlSet\Services\tb710batt\Parameters" /v EnableAdspApps /t REG_DWORD /d 1 /f
reg add "HKLM\SYSTEM\CurrentControlSet\Services\tb710batt\Parameters" /v RxTrace        /t REG_DWORD /d 0 /f
reg add "HKLM\SYSTEM\CurrentControlSet\Services\tb710batt\Parameters" /v SelfTestGpr    /t REG_DWORD /d 1 /f
```

## Bring-up order (the invariant to preserve)

```
VERSION → VERSION_ACK → [+200 ms] OPEN PMIC → remote OPEN PMIC → OPEN_ACK + OPEN PMIC
        → remote INTENT (PMIC) → READY  ──▶  battery polling every 3 s
        → [EnableAdspApps=1] adsp_apps OPEN · OPEN_ACK · remote OPEN · intents → READY
```

Never send an `OPEN`, `INTENT` or `SIGNALS` for a channel that is not both-sided; never send
anything for a second channel before `PMIC_RTR` is `READY`.

## Log lines to grep on the device (`C:\Windows\tb710batt.log`)

```
TB710BATT v1.0.0.3 started
TB710BATT v1.0.0.3 cfg: EnableAdspApps=0 RxTrace=1 SelfTestGpr=0
GLINK: sent VERSION 1
GLINK: rx cmd=1 p1=1 p2=0 ch=x                       <- VERSION_ACK
GLINK: rx VERSION_ACK v=1
GLINK: rx cmd=2 p1=<rcid> p2=19 ch=0                 <- ADSP announces the battery channel
GLINK: remote OPEN PMIC_RTR_ADSP_APPS rcid=<rcid>
GLINK: rx cmd=7 ... / GLINK: rx cmd=5 p1=<rcid> p2=1 ch=0
GLINK: sent OPEN PMIC_RTR_ADSP_APPS lcid=1
GLINK: rx cmd=4 p1=1 p2=0 ch=0                   <- lcid 1 = PMIC_RTR
GLINK: rx OPEN_ACK lcid=1
GLINK: PMIC_RTR_ADSP_APPS READY!
SAMPLE #1: soc=..% (raw=..) V=....mV I=...mA P=...mW st=.. ps=0x.. usb=..(....mV) T=....dK ...
```

Audio channel enabled (`EnableAdspApps=1`) — healthy sequence, after the battery is `READY`:

```
GLINK: adsp_apps OPEN attempt #1
GLINK: sent OPEN adsp_apps lcid=2
GLINK: rx OPEN_ACK lcid=2
GLINK: rx remote OPEN adsp_apps rcid=<n>            (as: rx cmd=2 … ch=1 + remote OPEN adsp_apps)
GLINK: adsp_apps READY!
[GPR] self-test APM_CMD_GET_SPF_STATE st=0x00000000 rspOp=0x02001007 status=<spf state>
```

Failure shapes you can now tell apart:

| Log | Meaning |
|---|---|
| `GLINK: rx cmd=.. p1=.. p2=.. ch=..` up to 200 lines then silence | ADSP really has nothing to say — channel refused / ADSP stuck |
| `GLINK: pmic handshake retry #N ver=1 ack=1 remote=0` | our `OPEN` was acked but the ADSP never announced the channel (the v1.0.0.1 stall signature) |
| `GLINK: pmic handshake retry #N ver=1 ack=0 remote=1` | the opposite: ADSP opened, our `OPEN` was dropped |
| `GLINK: adsp_apps OPEN attempt #N` × N, then `[GPR] adsp_apps still closed after 30 OPEN attempts (ack=1 remote=0), giving up; battery unaffected` | the ADSP genuinely refuses the second channel |
| `GLINK: rx malformed … why=<n>` | structural reject: 1 OPEN name length, 2 INTENT count, 3 TX_DATA length, 4 RX assembly overflow |
| `GLINK: rx reject … why=<n>` | well-formed but refused: 5 unknown channel name, 6 `adsp_apps` while `EnableAdspApps=0`, 7 unknown rcid, 8 TX_DATA for an unknown channel |
| `[GPR] self-test skipped: set Parameters\EnableAdspApps=1` / `… battery channel not ready` / `… adsp_apps not open` | self test is registry gated and now needs the audio channel, which needs the battery channel first |

`ch=` in the frame trace is the channel index (`0` = PMIC_RTR_ADSP_APPS, `1` = adsp_apps,
`x` = not a channel carry), derived per command: `OPEN` by channel name, `OPEN_ACK`/`CLOSE_ACK`
by our own `lcid`, `INTENT`/`RX_*`/`TX_DATA`/`CLOSE` by the sender's `rcid`, and `x` for
`VERSION`/`VERSION_ACK`/`SIGNALS`/`READ_NOTIF`.

## GLINK routing (unchanged from v1.0.0.1)

Local channel ids: `PMIC_RTR_ADSP_APPS` = **1**, `adsp_apps` = **2**.
Per-channel state is `GLINK_CH Chan[2]`; `RemoteIntents[]` is matched as the pair `(Cid, Id)`
because GLINK numbers intents per remote channel. RX dispatch in `GlinkPollRxLocked`: `OPEN` →
name lookup → `Rcid`/`RemoteOpen` → own `OPEN_ACK` + our `OPEN`; `INTENT` → store against
`Cid`; `TX_DATA[_CONT]` → `GlinkChannelByRcid(p1)` (the sender's local id = our `rcid`),
reassembled per `RxAsmCid`, dispatched to the battery slot (`GLINK_CH_PMIC` →
`LastMsg`/`LastMsgSeq`) or to `GprOnPacket` (`GLINK_CH_ADSP`). Every call site holds the
existing `Ext->Lock` spinlock across a whole `TX_DATA` header + payload write, and never across
`SleepMs`.

## IOCTL ABI (DESIGN.md §4, unchanged)

`\Device\TB710ADSP` + `\??\TB710ADSP`, `FILE_DEVICE_UNKNOWN`, `FILE_DEVICE_SECURE_OPEN`,
exclusive `FALSE`, METHOD_BUFFERED, SDDL `D:P(A;;GA;;;SY)(A;;GA;;;BA)`.
`TB710_IOCTL_GPR_SEND` (PASSIVE, blocking, 2 s timeout, one request at a time via a `KMUTEX`
try-lock) and `TB710_IOCTL_ADSP_STATE`. GPR wire header (24 B): `word0 = (6<<4)|(total<<8)`,
`byte4 = dest_domain = ADSP(2)`, `byte5 = src_domain = APPS(3)`, `src_port@8`, `dest_port@12`,
`token@16`, `opcode@20`, payload@24.

## Not verifiable without hardware

1. Nothing ran on the tablet: cross-compile + link only.
2. Whether the SM8650 ADSP will open `adsp_apps` to this AP **after** `PMIC_RTR` is up. The
   active-then-answer open is the shape both reference drivers use, but only the tablet can
   confirm it; `EnableAdspApps=1` plus the trace above answers it in one boot.
3. Whether the ADSP echoes our GPR `token` (the matcher only checks opcode, as specified).
4. `GLINK_LOCAL_INTENT_SIZE` is 512 B, so a GPR response over 1024 B (`GLINK_RX_ASM_MAX`) is
   truncated/refused; requests are capped at 1024 B by the ABI.
5. `IoCreateDeviceSecure` and the `KMUTEX` try-lock are compile-verified only.
6. `g_AdspExt` is cleared on `IRP_MN_REMOVE_DEVICE`; an IOCTL already in flight can race the FDO
   teardown (only reachable on uninstall/disable).

## DESIGN.md discrepancy (needs the audio author's decision)

`woa-audio/DESIGN.md` §4 writes `u8 hdr[4] = { GPR_DOMAIN_ADSP(1), GPR_DOMAIN_APPS(2), 0, 0 }`.
The kernel in this repo (`include/dt-bindings/soc/qcom,gpr.h`) has `MODEM=1, ADSP=2, APPS=3`,
`audioreach.c` fills `dest_domain = ADSP(2)`, `src_domain = APPS(3)`, and `struct gpr_hdr` puts
`dest_domain` in byte 4, `src_domain` in byte 5 — so `{2, 3, 0, 0}`, which is what this driver
and both reference drivers write. DESIGN.md should be corrected.
