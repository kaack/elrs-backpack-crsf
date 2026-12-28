# ExpressLRS: CRSF between the handset and the TX backpack

A proposal for [ExpressLRS](https://github.com/ExpressLRS/ExpressLRS): let a handset Lua script and a TX backpack exchange CRSF frames on internal modules. Today the backpack UART only carries MSP.

| | |
| :--- | :--- |
| **Code** | [`kaack/ExpressLRS` `feat/tx-backpack-crsf-connector`](https://github.com/kaack/ExpressLRS/tree/feat/tx-backpack-crsf-connector) |
| **Design** | [DESIGN.md](DESIGN.md): architecture, safety guards, cost, alternatives |
| **Test kit** | [`firmware/`](firmware/) test backpack and [`lua/BpCrsfTest.lua`](lua/BpCrsfTest.lua) |

## The change in short

- A new `TXBackpackConnector` joins the TX's CRSF router, next to the USB connector.
- It is only active when the target has a backpack and **Backpack is On** in ExpressLRS Lua.
- Frames from the backpack can only reach the handset. It can never send channels, bind, model select or TX settings.
- MSP to and from the backpack is unchanged, so stock backpacks see no difference.
- Cost: about 700 B of flash and 96 B of RAM on ESP32.

## Try it

You need a radio with an internal ESP32 ExpressLRS module and a backpack (ESP8285 or ESP32-C3), such as a RadioMaster TX16S Mk2 or Boxer.

1. **Main TX:** build `Unified_ESP32_2400_TX_via_ETX` from the [code branch](https://github.com/kaack/ExpressLRS/tree/feat/tx-backpack-crsf-connector) and flash it as usual, for example with `src/python/binary_configurator.py --flash etx` and your binding phrase.
2. **Backpack:** flash the test firmware for your backpack chip:
   - **Easiest:** in ExpressLRS Lua run **WiFi Connectivity → Enable Backpack WiFi**, open the backpack's web page and upload `elrs-backpack-crsf-test-esp8285.bin` or `elrs-backpack-crsf-test-esp32c3.bin` from [Releases](../../releases).
   - **Or:** use any EdgeTX passthrough flashing method for the backpack.
3. **Script:** copy [`lua/BpCrsfTest.lua`](lua/BpCrsfTest.lua) to `/SCRIPTS/TOOLS/` on the SD card and run it from the Tools menu.

## What to expect

| Situation | Script shows |
| :--- | :--- |
| Backpack On | **Status: OK**, *Sent* and *Replies* counting up together, *Backpack got* matching *Sent*, a round trip time, *Device: CRSF Backpack Test* |
| Backpack Off in ExpressLRS Lua | **Status: no reply**. Nothing else changes |
| Stock ExpressLRS TX (without the change) | **Status: no reply** |

Also check:
- **ExpressLRS Lua → Backpack → Version** shows `crsf-test 0.1`. This uses the MSP path, which should still work.
- **ExpressLRS Lua → Other Devices** may list **CRSF Backpack Test**. ExpressLRS Lua finds it with its own device ping.

*Backpack got* is the number of pings the backpack received, sent back inside its reply. If it matches *Sent*, frames reach the backpack. If *Replies* matches too, frames come back.

## Restore the stock backpack

Flash the stock TX backpack firmware again with the ExpressLRS Configurator (**Backpack** tab, your radio's **TX Backpack** target, **EdgeTX Passthrough**). The test firmware has no Wi-Fi, so this is the way back.

## Build from source

```bash
cd firmware
pio run   # builds esp8285 and esp32c3
```

The backpack uses CRSF address `0x12` (Bluetooth Module/WiFi in the [CRSF spec](https://github.com/tbs-fpv/tbs-crsf-spec/blob/main/crsf.md#device-addresses)). To change it, build with `-D BACKPACK_CRSF_ADDRESS=0x..` and edit `BACKPACK` at the top of the Lua script.

## License

GPL-3.0, the same as ExpressLRS.
