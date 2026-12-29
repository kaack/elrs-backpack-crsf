# Design: CRSF between the handset and the TX backpack

| | |
| :--- | :--- |
| **Status** | Proposal. Code ready on a fork branch; hardware verified on RadioMaster TX16S Mk2 |
| **Branch** | [`kaack/ExpressLRS` `feat/tx-backpack-crsf-connector`](https://github.com/kaack/ExpressLRS/tree/feat/tx-backpack-crsf-connector) |
| **Test kit** | [Test backpack firmware](firmware/) and [handset Lua script](lua/BpCrsfTest.lua) in this repo |
| **Base** | `master` (`4.2.0-RC1`) |
| **Scope** | TX firmware only. No change to RX firmware, config storage, Lua or the web UI |

## 1. Summary

A handset Lua script can talk to the TX module over CRSF, but it cannot talk to a backpack inside the radio. The backpack UART on internal modules only carries MSP.

This change adds a `TXBackpackConnector`, a CRSF router connector for the backpack UART, built like the existing `TXUSBConnector`. When Backpack is enabled, extended CRSF frames can pass between the handset and a backpack that understands CRSF. MSP traffic to and from the backpack is unchanged. Frames from the backpack are filtered so it can only reach the handset side. It can never send channels or commands to the TX module.

## 2. Background

The TX firmware routes CRSF through `CRSFRouter`. Each port is a connector:

| Connector | Port | Carries |
| :--- | :--- | :--- |
| `CRSFHandset` | Handset UART | Channels, Lua parameters, telemetry to the handset |
| `TXOTAConnector` | Radio link | Frames to and from the receiver and flight controller |
| `TXUSBConnector` | USB serial (`TxUSB`) | CRSF tools on USB |
| **None today** | **Backpack UART (`BackpackOrLogStrm`)** | **MSP only** |

The router learns which connector reaches which device address, from the `orig_addr` of frames it receives and from heartbeats. Frames for an unknown address go to all connectors.

On internal modules the backpack has its own UART, and `TxUSB` is not set up. So nothing that talks CRSF can reach the backpack, even though it is wired to the TX and the handset Lua is already on the CRSF bus.

## 3. Goals and non-goals

**Goals**

- Let a handset Lua script and a CRSF-capable backpack exchange extended CRSF frames.
- Opt-in through the existing Backpack setting. No new setting.
- No change for users of the stock backpack firmware, and no change to MSP.
- A backpack must not be able to affect the radio link: no channels, no bind, no model select, no TX settings.
- Small and self-contained: a new connector, with minimal edits to existing files.

**Non-goals**

- Changing the stock Backpack firmware or its MSP protocol.
- Flashing changes (passthrough or bootloader entry). These are left to a possible separate PR.
- Routing simple (non-extended) frames such as telemetry to the backpack. Telemetry already reaches the backpack wrapped in MSP (`MSP_ELRS_BACKPACK_CRSF_TLM`).
- Letting the backpack reach the receiver or flight controller.

## 4. Use cases

1. **Race timing on the radio.** A Wi-Fi backpack connects to a race timing server. A Lua script shows heats, lap times and race status, and lets the pilot ready up from the radio. This is the case behind this change ([SlapRF Link](https://slaprf.link)). It runs today only on a patched TX firmware that hard codes one address.
2. **Backpack settings from the radio.** A backpack can answer CRSF parameter reads and writes, so Lua can show and change its settings without Wi-Fi.
3. **Other CRSF tools on the backpack.** Any backpack firmware that speaks CRSF (logging, bridges, lap timers) can use the same path, with no TX change per project.

## 5. Design

### 5.1 Components

```mermaid
flowchart LR
    H["Handset Lua<br/>(CRSFHandset)"] <--> R["CRSFRouter"]
    R <--> E["TXModuleEndpoint<br/>(the TX itself)"]
    R <--> O["TXOTAConnector<br/>(radio link)"]
    R <--> U["TXUSBConnector"]
    R <--> B["TXBackpackConnector<br/>(new)"]
    B <--> P["Backpack UART<br/>(BackpackOrLogStrm)"]
    M["MSP parser<br/>(unchanged)"] <--> P
```

`TXBackpackConnector` ([`src/lib/tx-crsf/TXBackpackConnector.cpp`](https://github.com/kaack/ExpressLRS/blob/feat/tx-backpack-crsf-connector/src/lib/tx-crsf/TXBackpackConnector.cpp)) has two jobs:

- `forwardMessage()`: the router calls it with frames for the backpack, and it writes them to the backpack UART.
- `processByte()`: it reads CRSF frames from the backpack UART and hands accepted frames to the router.

### 5.2 When it is active

`TXBackpackConnector::isEnabled()` is true only when all of these hold:

| Condition | Why |
| :--- | :--- |
| `OPT_USE_TX_BACKPACK` | The hardware has a backpack |
| `!config.GetBackpackDisable()` | Backpack is On (the existing Lua setting) |
| `config.GetLinkMode() != TX_MAVLINK_MODE` | The backpack UART carries MAVLink in that mode |
| `!firmwareOptions.is_airport` | Airport uses the UART for raw serial |
| `BackpackOrLogStrm != TxUSB` | Backpack shares UART0 with USB. `TXUSBConnector` already skips writing here for the same reason |

It is checked on every frame and byte, so turning Backpack off takes effect at once without a reboot.

### 5.3 Handset to backpack

```mermaid
sequenceDiagram
    participant L as Handset Lua
    participant R as CRSFRouter
    participant B as TXBackpackConnector
    participant P as Backpack
    L->>R: Extended frame, dest = backpack address
    R->>B: forwardMessage() (address learned, or unknown so sent to all)
    B->>P: Raw CRSF frame on backpack UART
    P->>B: Reply, dest = 0xEA, orig = backpack address
    B->>R: processMessage() after checks
    Note over R: Router now knows the backpack address
    R->>L: Delivered to the handset only
```

- Only extended frames (type `0x28` and up) are forwarded. Periodic telemetry is not written to the backpack UART.
- Frames longer than `CRSF_MAX_PACKET_LEN` are dropped.
- Frames addressed to the TX module (`0xEE`) are handled by `TXModuleEndpoint` and never reach the backpack. This is existing router behaviour.

### 5.4 Backpack to handset

Bytes from the backpack UART go through `ParseMSPData()` in `tx_main.cpp`. That function now offers each byte to the connector first, but only while no MSP packet is in progress:

```cpp
// CRSF frames from the backpack are only looked for between MSP packets
if (msp.isIdle() && backpackConnector.processByte(buf[i]))
{
  continue;
}
```

The connector collects a frame when it sees a CRSF start byte (`0xC8`, `0xEA` or `0xEC`, the same set as `CRSFParser`). It checks the length byte and the CRC, then applies the filter in 6.1. An invalid length or a bad CRC resets the reader at once, so a damaged frame costs at most one frame.

### 5.5 Address learning

No backpack address is hard coded. The router learns it in one of two ways:

- **From the first reply:** `CRSFRouter::processMessage()` already calls `addDevice(orig_addr)` for extended frames from a connector.
- **From a heartbeat** (`CRSF_FRAMETYPE_HEARTBEAT`) that the backpack sends at boot. Then the router knows the address before the handset sends anything (see 9).

The backpack picks its own address. It should use one the [CRSF spec](https://github.com/tbs-fpv/tbs-crsf-spec/blob/main/crsf.md#device-addresses) assigns to its role. The test backpack uses `0x12` (Bluetooth Module/WiFi), which fits a Wi-Fi backpack.

### 5.6 MSP coexistence

MSP and CRSF share the backpack UART:

- While an MSP packet is in progress, every byte goes to MSP, so CRSF start bytes inside MSP payloads (for example head tracking data) are ignored.
- While a CRSF frame is in progress, every byte goes to the CRSF reader, so `$X` inside a CRSF payload does not start MSP.
- Between packets, `$` still starts MSP as before. Only the three CRSF start bytes start a CRSF frame, and only when the connector is enabled.

With Backpack Off, or on targets without a backpack, `processByte()` returns `false` at once and MSP parsing is exactly as before.

## 6. Safety

### 6.1 Inbound filter

A backpack is a second processor running its own firmware. It must not be able to affect the radio link, even through a bug or line noise that happens to pass CRC8 (about 1 in 256 for a misframed packet).

`TXModuleEndpoint::handleRaw()` treats any `RC_CHANNELS_PACKED` frame as stick input, from any connector. `TXModuleEndpoint::handleMessage()` acts on bind and model select commands, both when addressed to the TX and when broadcast. The OTA path already guards against this. See the comment in `loop()`: *"RC channels only come from the handset"*.

So frames from the backpack are only passed to the router if they are:

| Accepted | Condition |
| :--- | :--- |
| Heartbeat | `type == CRSF_FRAMETYPE_HEARTBEAT` and `frame_size >= 4`. Only teaches the router the address |
| Extended frame for the handset | `type >= 0x28`, `frame_size >= 4`, and `dest_addr` is `0xEA` (handset) or `0xEF` (ELRS Lua) |

Everything else is dropped: channels, telemetry, any frame for the TX (`0xEE`), broadcast frames (`0x00`), and frames for the receiver or flight controller (which would go over the air).

### 6.2 Summary of guards

| Risk | Guard |
| :--- | :--- |
| Backpack sends stick data | Simple frames are dropped (6.1) |
| Backpack triggers bind or model select | Frames for `0xEE` and broadcast frames are dropped (6.1) |
| Backpack sends frames over the air | Only handset addresses are accepted (6.1) |
| Users who do not want it | Off whenever Backpack is Off (5.2) |
| Stock backpack firmware confused by CRSF | It parses MSP only and ignores other bytes. Only extended frames for unknown or backpack addresses reach it, which is low volume |
| Damaged or partial frames | Length and CRC checks, reset on the first error (5.4) |
| MSP broken by CRSF bytes | Parsers never run at the same time (5.6) |

## 7. Cost

Measured against `master` with the same build flags:

| Target | Flash | RAM |
| :--- | :--- | :--- |
| `Unified_ESP32_2400_TX` | +704 B | +96 B |
| `Unified_ESP32S3_2400_TX` | +696 B | +96 B |
| `Unified_ESP8285_2400_TX` | +452 B | +128 B |

CPU cost per received byte is one `isIdle()` check and, while enabled, a few comparisons. On targets whose main TX chip is an ESP8285 the connector can never be enabled (`OPT_USE_TX_BACKPACK` is `false`). In the targets list that is only the RadioMaster T8L internal module. See 9 for options.

## 8. Alternatives considered

| Alternative | Why not chosen |
| :--- | :--- |
| **Wrap CRSF in MSP** (like `MSP_ELRS_BACKPACK_CRSF_TLM`) | Needs a new MSP command and wrapping on both sides. The backpack would still not be a CRSF device the router can address, so the reply path needs custom code in the TX. A connector reuses the router as it is. |
| **Forward one fixed address** (what the out-of-tree patch does today) | Hard codes one project's address in ELRS. Every other backpack project would need its own patch. Address learning works for any device. |
| **New Lua setting "Backpack CRSF: On/Off"** | Adds a setting, NVS storage and Lua text for little gain. The existing Backpack setting already says whether the backpack is in use, and the filter keeps the link safe either way. Easy to add later if maintainers prefer it. |
| **Reuse `CRSFParser`** | It passes every valid frame straight to the router, so the inbound filter could not be applied without changing the shared parser, which RX code also uses. A small reader in the connector keeps RX untouched. |
| **Forward all frames, including telemetry** | Doubles traffic with data the backpack already gets through MSP. Extended frames are enough for Lua and parameter use. |

## 9. Limitations and open questions

- **Writes from two cores.** `devBackpack` sends MSP from the other core, and HAL locks are disabled (`CONFIG_DISABLE_HAL_LOCKS=1`), so bytes from the two cores can interleave on the backpack UART. This already happens today for telemetry and Wi-Fi MSP. This change adds traffic on the same path. Both protocols have checksums, so the receiver drops a mixed frame. A shared lock or queue could fix this for all writers, but it is outside this change.
- **First request before the address is known.** Until the backpack replies or sends a heartbeat, the router does not know its address and sends frames for it to all connectors, including the radio link. A backpack that sends a heartbeat at boot avoids this. That is a backpack-side change.
- **ESP8285 main TX size.** The connector is compiled into ESP8285 TX builds even though it can never be enabled there (+452 B). This is about the main TX chip, not the backpack chip: ESP8285 backpacks work fine with an ESP32 TX. Only the RadioMaster T8L uses an ESP8285 main TX. The connector could be left out with `#if defined(PLATFORM_ESP32)`, at the cost of a few more lines in `tx_main.cpp`. Open to either.
- **Opt-in through the existing setting.** Backpack is On by default, so all internal-module users get the connector. The filter and the stock backpack's MSP-only parsing make this safe, but a separate setting is possible if preferred (see 8).

## 10. Testing

**Unit tests** (`test/test_tx_backpack_crsf`, runs in `native` and `native-asan`):

| Test | Checks |
| :--- | :--- |
| `test_disabled_unless_backpack_is_enabled` | Every enable condition in 5.2 |
| `test_backpack_off_sends_nothing_and_ignores_crsf_but_keeps_msp` | Backpack Off: no output, CRSF ignored, MSP still works |
| `test_sends_extended_frames_but_not_telemetry` | Telemetry not forwarded, extended frames forwarded byte for byte |
| `test_reply_goes_to_handset_and_router_learns_backpack_address` | Reply reaches only the handset, and later requests reach only the backpack |
| `test_heartbeat_teaches_address_before_first_request` | Heartbeat stops frames for the backpack going over the air |
| `test_backpack_cannot_send_channels_or_commands_to_the_tx` | Channels, bind (direct and broadcast), model select and frames for the receiver are all dropped. With the filter removed this test fails |
| `test_msp_and_crsf_bytes_inside_each_other_do_not_confuse_parsing` | Payloads containing the other protocol's framing bytes |
| `test_recovers_after_bad_crc_and_bad_length` | Parsing resumes cleanly after damaged frames |

The full `native` and `native-asan` suites pass (262 tests).

**Test kit:** this repo has a small [test backpack firmware](firmware/) for the ESP8285 and ESP32-C3 backpack chips, and a [handset Lua script](lua/BpCrsfTest.lua). The backpack sends heartbeats, answers CRSF device pings with a device info frame that carries its ping count, and answers the MSP version request. The script pings it and shows sent and received counts and the round trip time. Anyone with an internal ELRS module can repeat the test without other hardware. See the [README](README.md).

**Builds:** `Unified_ESP32_2400_TX_via_UART`, `Unified_ESP32S3_2400_TX_via_UART`, `Unified_ESP32_LR1121_TX_via_UART`, `Unified_ESP32C3_2400_TX_via_UART`, `Unified_ESP8285_2400_TX_via_UART`, `Unified_ESP32_2400_TX_via_ETX`, `Unified_ESP32_2400_RX_via_UART`.

**Hardware:** verified on a **RadioMaster TX16S Mk2** (internal ESP32 TX, backpack at 460800 baud):

- [x] `ExpressLRS.lua` works, and the backpack version is shown (MSP path)
- [x] Lua to backpack CRSF exchange works with Backpack On
- [x] Backpack Off stops the exchange cleanly; turning Backpack back On recovers the link without a reboot
- [x] Bound to a 4.x receiver (Betaflight 2026.12.2 `ELRSV4` SPI whoop): live hover with sticks, switches, and telemetry normal while Lua actively talks to the backpack
- [x] ELRS UID sync to the backpack works as before

## 11. Rollout and risk

- **Default:** active for any target with a backpack when Backpack is On (the default). Users with the stock backpack firmware see no difference.
- **Turning it off:** set Backpack to Off. No reboot is needed.
- **Reverting:** revert the single commit. No config, NVS or protocol versions change, so up- and downgrades are unaffected.
