# MeshCore RNode: scoping pass

Date: 2026-12-02. Scoping only. No firmware written. Nothing flashed. Nothing committed.

## Result first

- The idea is buildable. No blocker found.
- Both boards have MeshCore variants in the gateway tree. T096 is an nRF52840.
- The tunnel codec and the policy parser reuse unchanged. The tunnel engine and mesh role must be rewritten without Reticulum.
- The apps do reject a device whose reported radio settings differ. The device must echo back what the app sets.
- A 300 byte packet is 5 channel messages today. About 12 s zero hop, about 24 s flood (calculated, not on radio).
- Link setup over flood is likely too slow for the app's timeout (guess). Zero hop likely fits.

## How to read the marks

| Mark | Meaning |
|---|---|
| [SRC] | Read from source in this session. File named. |
| [RUN] | Run on a host in this session and seen. |
| [CALC] | Arithmetic on [SRC] values. Not measured. |
| [GUESS] | A guess. Not verified. |
| [ND] | Not determined. |
| NOT_EXECUTED | Not run at all. |

## Where this ran, and what that limits

- [RUN] This session ran in a Linux cloud container, not on your Mac. The paths under `/Users/gm` do not exist here.
- [RUN] The gateway source I read is a fresh clone of `genemichael/rns-gateway` at commit `fd0113c`. If your Mac folder has newer uncommitted work, I did not see it.
- [ND] `/Users/gm/Documents/radiocore` was not reachable. Not read.
- [RUN] The gateway's host tests pass here: `./scripts/run_host_tests.sh` (codec, PropPolicy, BLE fragmentation).
- Step 4 asked for a run on the Mac. It ran on Linux. NOT_EXECUTED on the Mac. The script is plain `c++ -std=c++17` and should be rerun there.
- The first pass edited no gateway file. Since then this file moved into the fork, see section 10.

Files:

- `examples/meshcore_rnode/SCOPING.md` (this file)
- `test/host/measure_fragments.cpp`, `scripts/measure_fragments.sh` (the measurement)

## 1. The two boards

### Heltec T096

- [SRC] MeshCore variant folder: `variants/heltec_t096`. Board file: `boards/heltec_t096.json`.
- [SRC] MCU: nRF52840 (`"mcu": "nrf52840"`, SoftDevice S140 6.1.1, Adafruit nRF52 core).
- [SRC] Radio: SX1262 (`RADIO_CLASS=CustomSX1262`) with a KCT8103L power amplifier. TCXO 1.8 V.
- [SRC] Limits in the board file: app flash 815104 bytes, RAM 235520 bytes. No PSRAM. No WiFi.
- [SRC] Display ST7735 TFT. GPS pins defined. USB product string `HT-n5262G`.
- [SRC] Existing envs: `Heltec_t096_repeater`, `_room_server`, `_sensor`, `_companion_radio_ble`, `_companion_radio_usb`, `_kiss_modem`. Upload by nrfutil (UF2).
- [ND] That the board on your desk is the same product this variant targets. I did not check Heltec's product page. Compare the label on your board with `HT-n5262G`.

### Heltec WiFi LoRa 32 V4

- [SRC] MeshCore variant folder: `variants/heltec_v4`. Board file: `boards/heltec_v4.json`.
- [SRC] MCU: ESP32-S3. Flash 16 MB. PSRAM 2 MB (qspi).
- [SRC] Radio: SX1262 with GC1109 or KCT8103L amplifier pins.
- [SRC] OLED SSD1306. Gateway envs already exist for this board (`heltec_v4_rns_gateway_*`).

## 2. RNode protocol: what a device must answer

Sources read (HEAD commits at the time of reading):

- Python Reticulum `88bbf93`: [RNodeInterface.py](https://github.com/markqvist/Reticulum/blob/master/RNS/Interfaces/RNodeInterface.py), [Android/RNodeInterface.py](https://github.com/markqvist/Reticulum/blob/master/RNS/Interfaces/Android/RNodeInterface.py), [Packet.py](https://github.com/markqvist/Reticulum/blob/master/RNS/Packet.py), [Link.py](https://github.com/markqvist/Reticulum/blob/master/RNS/Link.py), [Transport.py](https://github.com/markqvist/Reticulum/blob/master/RNS/Transport.py), [Reticulum.py](https://github.com/markqvist/Reticulum/blob/master/RNS/Reticulum.py), [Identity.py](https://github.com/markqvist/Reticulum/blob/master/RNS/Identity.py), [Resource.py](https://github.com/markqvist/Reticulum/blob/master/RNS/Resource.py)
- RNode firmware `56775c5`: [RNode_Firmware.ino](https://github.com/markqvist/RNode_Firmware/blob/master/RNode_Firmware.ino), [Utilities.h](https://github.com/markqvist/RNode_Firmware/blob/master/Utilities.h), [Bluetooth.h](https://github.com/markqvist/RNode_Firmware/blob/master/Bluetooth.h), [Config.h](https://github.com/markqvist/RNode_Firmware/blob/master/Config.h), [Framing.h](https://github.com/markqvist/RNode_Firmware/blob/master/Framing.h)
- LXMF `15ca16f`: [LXMessage.py](https://github.com/markqvist/LXMF/blob/master/LXMF/LXMessage.py), [LXMRouter.py](https://github.com/markqvist/LXMF/blob/master/LXMF/LXMRouter.py)
- Columba `00108d7`: [columba_rnode_interface.py](https://github.com/torlando-tech/columba/blob/main/rns-backend-py/src/main/python/columba_rnode_interface.py), [KotlinRNodeBridge.kt](https://github.com/torlando-tech/columba/blob/main/rns-host/src/main/kotlin/network/columba/app/rns/host/rnode/KotlinRNodeBridge.kt)

### Framing

- [SRC] KISS framing. FEND `0xC0`, FESC `0xDB`, TFEND `0xDC`, TFESC `0xDD`. Frame is `FEND, command, escaped data, FEND`.
- [SRC] Largest data frame the host accepts is 508 bytes (`HW_MTU = 508`). Firmware `MTU` is 508 too.

### Bluetooth LE

- [SRC] Service is Nordic UART: `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`. App writes to `6E400002`. Device notifies on `6E400003`.
- [SRC] Desktop Python scan filter: the advertisement must list that service, the device must be bonded, and the name must start with `RNode ` unless a name or address is configured.
- [SRC] Android path in Reticulum: picks a device whose name starts with `RNode ` or equals the configured name. Requests ATT MTU 512. If the MTU update does not complete in 4 s it tears the connection down.
- [SRC] Columba lists bonded devices whose name starts with `RNode `.
- [SRC] Real firmware names itself `RNode XXXX` (two hex bytes), pairs with a 6 digit passkey, and bonds with MITM protection.
- So the device must: advertise the UART service, be named `RNode <something>`, support passkey bonding, and accept an MTU exchange.
- [GUESS] Answering the MTU request with a smaller MTU than 512 is accepted. KISS is a byte stream, so the size should not matter.

### Handshake, in order

All [SRC] from `configure_device`, `detect`, `initRadio`, `validateRadioState`.

1. App connects, waits 2 s, then sends in one write: `DETECT` (`0x08`, `0x73`), `FW_VERSION` (`0x50`, `0x00`), `PLATFORM` (`0x48`, `0x00`), `MCU` (`0x49`, `0x00`).
2. App waits up to 5 s over BLE for `DETECT` with `0x46`. No answer means disconnect.
3. App sends `FREQUENCY`, `BANDWIDTH`, `TXPOWER`, `SF`, `CR`, optionally `ST_ALOCK` and `LT_ALOCK`, then `RADIO_STATE` `0x01`.
4. App waits 1 s (2 s on Android when the platform byte says ESP32) and compares what the device reported with what it set.
5. Data flows as `CMD_DATA` (`0x00`) frames in both directions.
6. On detach the app sends `RADIO_STATE` `0x00` then `LEAVE` (`0x0A`, `0xFF`).

### Minimum command set

| Command | Code | App sends | Device must reply | Needed |
|---|---|---|---|---|
| DATA | 0x00 | escaped packet | same framing for received packets | yes |
| FREQUENCY | 0x01 | 4 bytes, Hz, big endian | echo 4 bytes | yes |
| BANDWIDTH | 0x02 | 4 bytes, Hz, big endian | echo 4 bytes | yes |
| TXPOWER | 0x03 | 1 byte dBm | echo 1 byte | yes |
| SF | 0x04 | 1 byte | echo 1 byte | yes |
| CR | 0x05 | 1 byte | echo 1 byte | yes (bitrate math) |
| RADIO_STATE | 0x06 | 0x00, 0x01 or 0xFF | 1 byte state | yes |
| DETECT | 0x08 | 0x73 | 0x46 | yes |
| LEAVE | 0x0A | 0xFF | nothing | accept |
| ST_ALOCK, LT_ALOCK | 0x0B, 0x0C | 2 bytes | optional echo | accept |
| READY | 0x0F | (flow control only) | 0x01 after each packet if the app enabled `flow_control` | optional |
| PLATFORM | 0x48 | 0x00 | 0x80 ESP32, 0x70 nRF52 | yes |
| MCU | 0x49 | 0x00 | 1 byte | yes |
| FW_VERSION | 0x50 | 0x00 | 2 bytes major, minor | yes |
| STAT_RSSI, STAT_SNR, STAT_BAT | 0x23, 0x24, 0x27 | none | device may send unasked | optional |
| display, framebuffer, ROM, WiFi, BT_CTRL | various | sometimes | ignore | ignore |

- [SRC] Firmware version must be at least 1.52. Below that, Python Reticulum calls `RNS.panic()`. Current firmware reports 1.86.
- [SRC] Unknown commands are safe to ignore. The host only reacts to frames it receives.

### Does the app reject mismatched radio settings? Yes.

- [SRC] `validateRadioState` fails the interface if: bandwidth differs, TX power differs, spreading factor differs, radio state differs, or frequency differs by more than 100 Hz. Coding rate is not compared.
- [SRC] On failure Python closes the port and logs "reported radio parameters did not match". Same checks in the Android file.
- [SRC] Columba overrides only TX power (it adopts the device's value). All other checks stay fatal.
- Consequence: the device must echo back whatever the app set, and keep its real MeshCore radio settings to itself. The other choice is making the user type the real MeshCore values into the app, which breaks whenever they differ by one digit.
- [SRC] The app computes its bitrate from the echoed SF, CR and bandwidth (`updateBitrate`). Its link timeouts use that bitrate. See section 4.

### Per app

- Sideband: [SRC] [Sideband](https://github.com/markqvist/Sideband) at `709a5c8`, `sbapp/sideband/core.py`, creates `RNS.Interfaces.Android.RNodeInterface`. Same handshake as above. It can pass a network name and key (IFAC) to the interface. Those must stay empty for this device.
- Columba: [SRC] subclasses the upstream Android RNodeInterface. Same handshake. BLE transport is its own Kotlin code. Needs a bonded device named `RNode ...`.
- Ratspeak: [SRC] read after your answers. It is not the same. See section 9.
- Actual connect of any app to this device: NOT_EXECUTED.

## 3. Gateway code: reuse and rewrite

### Reusable unchanged on both targets

- [SRC] `MeshCoreTunnelCodec.h/.cpp`. Includes only `<cstddef> <cstdint> <string> <vector>`. Gives fragment pack and parse, base64url, `RNSBIND` encode and parse, token extraction, link id preimage, path request target, broadcast test.
- [RUN] It compiles and passes its tests on a host. Compiling it for nRF52 or ESP32 in a new role: NOT_EXECUTED.
- [SRC] `PropPolicy.h/.cpp`. Includes only std headers and the codec. Its link id table (32 entries, oldest evicted) and its packet type walk are the model for the new size policy. The whitelist itself is not wanted here.
- [SRC] `MeshCoreLink.h`. The four call seam between tunnel and mesh. Only depends on `Arduino.h`.
- [SRC] The host test pattern in `scripts/run_host_tests.sh` and `test/host/`.

### Not reusable as is. Must be written.

| Piece | Why | Work |
|---|---|---|
| Tunnel engine | [SRC] `MeshCoreInterface` subclasses `RNS::InterfaceImpl`, uses `RNS::Bytes`, RNS logging, and persists state. 1080 lines. | Port the logic to a class with no Reticulum types: fragment queue, pacing, reassembly, merge of two lossy copies, dedup, announce and path request limits, air budget. [GUESS] Mostly mechanical. |
| Mesh role | [SRC] `MyMesh` uses FreeRTOS queues between two cores and SPIFFS. | A smaller `BaseChatMesh` subclass that joins one channel and implements `MeshCoreLink`. Single loop on nRF52. |
| RNode KISS layer | [SRC] Nothing like it exists. `examples/kiss_modem` is a plain TNC with different commands. | New, pure C++, host testable: KISS parser, command table from section 2, echo store. |
| BLE byte stream | [SRC] Gateway `BleInterface.h` speaks ble-reticulum, not RNode. MeshCore's `SerialBLEInterface` (both platforms) uses the same Nordic UART service and PIN bonding but is frame based with a 176 byte cap. | New stream transport per platform, modelled on those two helpers. |
| Size policy | New. | Section 5. Pure C++, host testable, sits beside PropPolicy. |
| SHA-256 for link ids | [SRC] Gateway uses rweather Crypto `SHA256`. | [GUESS] Same library is available on both targets through MeshCore. Not checked for nRF52. |
| Config and storage | [SRC] Gateway uses a WiFi portal and SPIFFS. T096 has no WiFi. | Channel name and key need another way in on T096. Open question 4. |

### Does any tunnel setting have to match between devices?

- [SRC] Fragment payload size does not have to match. The receiver joins fragments by index and trusts `frag_total` from the header. It never assumes a size.
- [SRC] Hard limit: `"<node name>: "` plus the fragment text must fit 160 chars (`MAX_TEXT_LEN`). Over that, `sendGroupMessage` silently truncates and the fragment is corrupt.
- [SRC] Gateway default is 64 payload bytes, which is 98 chars of text.
- Must match: channel name and key, radio settings, the `RNS:` text format.
- [SRC] Flood versus zero hop is a per sender setting (`tunnel_flood`). A mismatch does not break decoding. It changes who hears whom.
- [SRC] `RNSBIND` discovery and unicast routing are optional. The codec has an edge capability flag (`E`). [GUESS] A first build can stay channel only and never bind.

## 4. Measurement: fragments per packet

- [RUN] Tool: `scripts/measure_fragments.sh`. It builds every fragment with the gateway's real codec, decodes it, and checks the rebuilt packet equals the input.
- [RUN] Fragment counts and text lengths below are from that run.
- [CALC] Bytes on air, airtime and totals. LoRa formula with the gateway's build flags (SF7, 62.5 kHz, CR 4/5, preamble 16), a 12 char node name (assumption), zero path bytes. Gaps: 2.5 s between fragments zero hop, 12 airtimes in flood, both [SRC] from `MeshCoreInterface.h`.
- NOT_EXECUTED on radio. No hop count was tested.

Payload 64 bytes per fragment (what the gateways use today):

| Packet | Fragments | Text chars | Bytes on air | Airtime | Zero hop total | Flood total |
|---|---|---|---|---|---|---|
| 100 | 2 | 158 | 218 | 0.8 s | 3.3 s | 6.3 s |
| 300 | 5 | 463 | 633 | 2.2 s | 12.2 s | 24.1 s |
| 500 | 8 | 768 | 1048 | 3.6 s | 21.1 s | 42.0 s |

Payload 96 bytes per fragment (fits the 160 char limit with a name up to 18 chars):

| Packet | Fragments | Zero hop total | Flood total |
|---|---|---|---|
| 100 | 2 | 3.3 s | 7.4 s |
| 300 | 4 | 9.4 s | 21.6 s |
| 500 | 6 | 15.5 s | 36.0 s |

- These totals are for the sender finishing its last fragment. Repeater delays per hop come on top. [ND] how much.
- [SRC] Each repeater waits a random 0 to about 2 airtimes before repeating (`Mesh::getRetransmitDelay`).

### Link setup timing

- [SRC] App side timeout for a link it opens: first hop timeout plus 6 s per hop. First hop timeout is 6 s plus 500 bytes times the per byte latency of the interface.
- [CALC] If the app is told SF7, 62.5 kHz, CR 5, its bitrate is about 2.7 kbit/s. Timeout is about 13.5 s for one hop, 19.5 s for two.
- [CALC] Link request is 86 bytes, proof is 118 bytes. Two fragments each at payload 64. Round trip is about 6.6 s zero hop and about 12.6 s flood, before repeater delays and queueing.
- [GUESS] Zero hop link setup fits. Flood link setup is marginal at one hop and likely fails with repeaters in between.
- [GUESS] Because the device echoes whatever radio settings the app sets, telling the app a slow profile (for example SF12) makes the app compute a low bitrate and wait longer. This is a lever, not a fix. Not tested.
- [ND] Whether link setup really completes. Needs two devices on air.

### LXMF single packet limits

- [CALC] from [SRC] constants: over a link, 319 bytes of content. Confirms your number.
- [CALC] from [SRC] constants: with no link (opportunistic), 287 bytes, not 295. Token overhead 48, key size 512 bits, LXMF overhead 112.
- [SRC] LXMF picks DIRECT (link) when no method is set. A DIRECT or PROPAGATED message at or under 319 bytes goes as one link packet. Over that it becomes a resource.

## 5. Size policy on paper

### What it reads

All [SRC] from `Packet.py` and the codec.

- Byte 0, flags: bit 7 IFAC, bit 6 header type, bit 5 context flag, bit 4 transport type, bits 3 to 2 destination type, bits 1 to 0 packet type.
- Byte 1: hops.
- Bytes 2 to 17: destination or link id. If bit 6 is set there are two addresses and the destination is bytes 18 to 33.
- Context byte: offset 18 with one address, offset 34 with two.
- Packet type: DATA 0, ANNOUNCE 1, LINKREQUEST 2, PROOF 3. Destination type: SINGLE 0, GROUP 1, PLAIN 2, LINK 3.
- Context values that mark resource transfer: `0x01` part, `0x02` advertisement, `0x03` part request, `0x04` hashmap update, `0x05` proof, `0x06` and `0x07` cancel.
- The context byte is in the clear even on a link. Only the payload is encrypted.

### Rules for packets from the app, in order

1. Shorter than 19 bytes or longer than 500: drop.
2. IFAC bit set: drop. The device cannot parse a masked packet. The app's interface must have no network name or passphrase.
3. ANNOUNCE: allow if under the announce limit. Limit per destination (gateway uses one per 10 minutes) plus a small global limit.
4. DATA to PLAIN (path request): allow, limited per queried destination, as the gateway does.
5. LINKREQUEST: allow. Hash the link id and remember it. Start that link's byte budget.
6. PROOF: allow. These are small and only answer something received.
7. DATA on a LINK:
   - context `0x01` to `0x05`: drop. This is the resource block.
   - context `0x06`, `0x07` (cancel), `0xFA` keepalive, `0xFC` close, `0xFE` RTT: allow, counted, never budget dropped. A link must be able to finish and close.
   - anything else: allow if the link's byte budget has room. Otherwise drop.
   - link id unknown: allow and start a budget. The device may have rebooted mid link.
8. DATA to SINGLE: allow under the global hourly byte budget. This is the opportunistic message.
9. DATA to GROUP: drop, as the gateway's policy does.
10. Global hourly byte budget over everything, as the gateway's `air_budget_bytes_h`.

### Rules for packets from the mesh, before the app sees them

- LINKREQUEST: remember its link id, so the app's proof and replies are counted on the right link.
- DATA on a LINK with context `0x01` to `0x05`: do not hand to the app. Otherwise the app answers a resource advertisement with a request, which rule 7 drops anyway.
- Everything else: hand to the app.

### Numbers to pick

- Per link budget. [GUESS] 3000 bytes per rolling 10 minutes. That is about six full single packet messages.
- Announce limit. [GUESS] One per destination per 10 minutes, and 4 per hour in total.
- These are placeholders for you to set.

### What the sender sees when something is dropped

- [SRC] The RNode protocol has no usable "refused" signal. The host treats error codes `0x01`, `0x02` and any unknown code as fatal and raises `IOError`. Only `0x05` (memory low) and `0x06` (modem timeout) are shown without killing the interface, and both would be false statements.
- So drops are silent on the wire.
- [SRC] A dropped resource advertisement is retried by Reticulum up to 4 times (`MAX_ADV_RETRIES`), then the resource fails. LXMF then retries delivery, up to 5 attempts 10 s apart (`MAX_DELIVERY_ATTEMPTS`, `DELIVERY_RETRY_WAIT`).
- [GUESS] The user sees the message sit in "sending" for a minute or more, then "failed". No reason is shown.
- [GUESS] A dropped announce or a dropped over budget packet shows nothing at all in the app.
- The device should count drops by reason and show the last reason on its screen. That is the only honest feedback channel found.
- [GUESS] Side effect: fetching from a propagation node works only when each answer fits one packet. Larger sync answers are resources and will be blocked.

## 6. Per board differences

| | Heltec T096 | Heltec V4 |
|---|---|---|
| MCU | [SRC] nRF52840 | [SRC] ESP32-S3 |
| RAM | [SRC] 235520 bytes, no PSRAM | [SRC] internal plus 2 MB PSRAM |
| App flash | [SRC] 815104 bytes | [SRC] 16 MB chip |
| BLE stack | [SRC] SoftDevice S140 through Adafruit Bluefruit. MeshCore helper: `src/helpers/nrf52/SerialBLEInterface.cpp` | [SRC] Bluedroid through "ESP32 BLE Arduino". MeshCore helper: `src/helpers/esp32/SerialBLEInterface.cpp` |
| Threads | [GUESS] one main loop is enough | [SRC] gateway uses two cores with queues. Not needed without Reticulum. |
| Storage | [SRC] LittleFS (`CustomLFS`) | [SRC] SPIFFS |
| WiFi | none | present. Should stay off in this role. |
| Display | [SRC] ST7735 TFT | [SRC] SSD1306 OLED |
| RNode platform byte | 0x70 | 0x80 |
| Upload | [SRC] nrfutil, UF2 | [SRC] esptool |
| Gateway role builds here today | no | yes |

- [GUESS] The pure code uses `std::string`, `std::map`, `std::vector`. On the T096's 235 KB of RAM the reassembly table and queues need fixed caps. The gateway allows 16 partial packets and a 64 fragment queue. Smaller caps are fine for one app.
- [SRC] On Android the host waits 2 s instead of 1 s before validating when the platform byte says ESP32. Either value works.

## 7. Open questions for you

1. Echoing radio settings. The device must report back the app's values while running the real MeshCore values. Is that acceptable, with the real values shown on the device screen?
2. Device name. Apps find devices by the prefix `RNode `. Is `RNode MCxx` fine?
3. Where the project lives. It needs the MeshCore tree to build. Options: a new role folder in this fork (`examples/meshcore_rnode`, additive, same parity rule), or a second fork. I recommend the first. Your rule said its own folder, so I did not create anything under `examples/`.
4. How the channel name and key get into a T096. It has no WiFi portal. Options: MeshCore's serial CLI, or a build time local ini as the gateway does. Which do you want?
5. Zero hop or flood for this device. Flood doubles the time and probably breaks links.
6. Should the device send `RNSBIND` so gateways can unicast to it with ACKs? That is faster and more reliable, but adds the discovery and contact code. I suggest later.
7. Budget and announce numbers in section 5.
8. Which app first? Columba's handshake is confirmed from source. Ratspeak is unknown.
9. Is the T096 on your desk the `HT-n5262G`?
10. Pairing. Fixed PIN as MeshCore's companion firmware does, or a random passkey on the screen as real RNodes do?

## 8. Recommended first build step

Host only. No board, no flash.

1. Write `RNodeKiss` (KISS parser, command table, echo store) and `SizePolicy` as pure C++ in this folder.
2. Add host tests. One test replays the exact byte sequence Python Reticulum sends at connect and checks every reply. Others feed packets with each context value through the policy.
3. Then port the tunnel engine off Reticulum, also on the host, and test it against the gateway's codec tests.

After that, the first hardware target should be the V4. The gateways already run there, so a failure points at the new code and not at the board. The T096 follows once the pure code is proven. Both need your word before any flash.

## 9. Second pass: your answers, Ratspeak, upstream

### Decisions (your answers, 2026-12-02)

1. Echo the app's radio settings. Run the real MeshCore settings. Show the real ones on the screen.
2. Name `RNode MCxx`.
3. Project lives in this fork as a new role folder, `examples/meshcore_rnode`. Additive only. Latest MeshCore. MeshCore's dependency may be updated.
4. Channel name and key come from a build time local ini for now.
5. Flood.
6. Send `RNSBIND`, so gateways can unicast to the device.
7. Per link budget 15000 bytes per rolling ten minutes. Announces once per destination per five minutes, four per hour in total. A test override must exist.
8. Columba first. Ratspeak checked below.
9. The T096 is the `HT-n5262G`.
10. Random passkey on the display. Screenless devices get a generic passkey set in their package.

### Ratspeak is not the same as Columba

Sources read: [ratspeak/reticulum-rs](https://github.com/ratspeak/reticulum-rs) at `3acf3d3`, files `crates/rns-interface/src/rnode.rs`, `rnode_protocol.rs`, `rnode_capabilities.rs`, `rnode_capability_preflight.rs`, `ble_rnode.rs`. App repo: [ratspeak/Ratspeak](https://github.com/ratspeak/Ratspeak) at `4bc3012`.

- [SRC] Ratspeak has its own Rust RNode driver. It does not use the Python code.
- [SRC] Same service UUIDs. Scan matches names starting with `RNode`. Same minimum firmware version, 1.52. Same 100 Hz frequency tolerance.
- [SRC] Extra step: a capability preflight. It sends `ROM_READ` (`0x51`, `0x00`) and waits up to 5 s over BLE for a `ROM_READ` reply carrying the EEPROM image.
- [SRC] The image must be at least 156 bytes. If byte `0x9B` is not `0x73` the device counts as "unprovisioned" and is admitted with generic limits. If it is `0x73`, bytes `0x0B` to `0x1A` must be the MD5 of bytes `0x00` to `0x0A`, and byte 1 is a model code checked against a table of known radios and their frequency and power limits.
- [SRC] A `CMD_ERROR` frame during preflight fails the connection. A reply with a wrong length for a known command fails it too. Unknown commands from the device are ignored.
- [SRC] It needs a coding rate echo as well. Python does not check that one.
- [SRC] It turns the radio off, then on, at startup. Both must be echoed.
- [ND] Whether the preflight is always on over BLE in the shipped app, or optional. The code has a "not requested" state.
- Consequence: add `ROM_READ` to the command table. Simplest safe reply is a 156 byte image with the lock byte clear ("unprovisioned"). [GUESS] The app may show the device as unprovisioned. Not tested.
- Columba and Python never send `ROM_READ` at connect, so the reply does no harm there. [SRC] for the Python connect path.
- NOT_EXECUTED against any app.

### Upstream MeshCore: the fork is behind

- [RUN] The fork's merge base with [meshcore-dev/MeshCore](https://github.com/meshcore-dev/MeshCore) is `d929643`, "version 1.17.1", 2026-08-14.
- [RUN] Upstream `main` is at `75b04ef`, 2026-11-14. That is 274 commits ahead of the merge base.
- "Most up to date MeshCore" therefore means a merge or rebase of the whole gateway fork first. I have not done it. It changes the gateway repo and needs your word.
- [ND] Whether the 274 commits touch `variants/heltec_t096`, `BaseChatMesh` or the BLE helpers.

### Effects of the answers

- Flood plus link setup. [GUESS] Section 4 says flood link setup likely misses the app's timeout. `RNSBIND` helps: unicast fragments wait 0.5 s between fragments instead of 12 airtimes, and are acknowledged ([SRC] `direct_frag_delay_ms`). It helps only toward peers the device has bound.
- [CALC] The 15000 byte budget will rarely bind in flood. A 500 byte packet takes about 42 s, so ten minutes carries about 14 full packets, roughly 7000 bytes. The hourly air budget is the limit that will bite first.
- Generic passkey on screenless devices. A passkey printed in a public package is known to everyone. Anyone in Bluetooth range could bond. [GUESS] The usual fix is a pairing window: bonding allowed only for a short time after a button press or after power on. Needs your decision.
- The test override for announce limits should be a build flag in the local ini, so a release build cannot ship with limits off.

### Still open

1. Word to bring the fork up to current upstream first, or build on 1.17.1 and update later.
2. Word to commit this folder. Today it exists only in a temporary container.
3. Pairing window for the generic passkey: yes or no, and how long.
4. Payload per fragment: stay at 64, or go to 96 (fewer fragments, node name limited to 18 chars).

## 10. Third pass: upstream update, more answers, EEPROM question

### Decisions (your answers)

1. Update the whole fork to current MeshCore first. Done, see below.
2. Commit. Done on branch `claude/affectionate-newton-suffme`.
3. Screenless devices: bonding only for 60 s after a button press.
4. Fragment payload 96 bytes for this device. Node name at most 18 chars.

### Upstream update

- [RUN] Merged `meshcore-dev/MeshCore` `main` at `75b04ef` (2026-11-14) into the branch. 274 upstream commits. One conflict, `README.md`, resolved to ours as the parity script prescribes.
- [RUN] `scripts/check_parity.sh upstream/main` passes after the merge.
- [RUN] `scripts/run_host_tests.sh` passes after the merge.
- [RUN] PlatformIO parses the merged config. All gateway envs are still listed.
- [SRC] Upstream changed three things the gateway role uses. Fixed in our own files:
  - `BaseChatMesh` has a new pure virtual, `onCLICommandRecv`. Added an empty override in `examples/rns_gateway/MyMesh.h`.
  - `MainBoard::setLoRaFemLnaEnabled` is gone. Upstream roles now call `board.attachDynamicPrefs(_prefs.getCustom())`. Same change in `examples/rns_gateway/MyMesh.cpp`.
  - Upstream role loops now call `board.loop()`. Added to `examples/rns_gateway/main.cpp`. It is a no-op on both gateway boards today.
- Firmware compile after the merge: reported by Gene from the Mac on 2026-12-03. `heltec_v4_rns_gateway_stationary` SUCCESS and `tbeam_supreme_rns_gateway_stationary` SUCCESS. Not seen by me. The other envs were not built. Running the merged firmware on a board: NOT_EXECUTED.
- [GUESS] The FEM receive gain setting now comes from a new key, `fem_rxgain`, in MeshCore's custom prefs. A gateway that had it set the old way may come up with it off. Check the boot log after the first flash.
- [SRC] Upstream changes that matter to the new role: T096 board code changed (48 lines), the nRF52 BLE helper changed (8 lines), `NRF52_POWER_MANAGEMENT` was removed from the T096 flags, and the nRF52 toolchain is now pinned.

### Does the EEPROM have to match for Sideband or Reticulum on Linux? No.

- [SRC] Python Reticulum's `RNodeInterface.py` defines `CMD_ROM_READ` but never sends it. Its connect path is detect, firmware version, platform, MCU, then radio settings. This is the code `rnsd`, NomadNet and MeshChat use on Linux.
- [SRC] The Android file is the same. Sideband and Columba use it.
- [SRC] So only Ratspeak reads the EEPROM at connect, and it accepts an unlocked image as "unprovisioned".
- [ND] `rnodeconf`, the RNode setup tool. I did not read it in this session. From memory, not verified: it reads the EEPROM, checks the checksum and a signature, and reports a device without them as unprovisioned or unverified. It is a setup tool, not needed to use the device.
- The device must ignore EEPROM writes and firmware update commands, so a setup tool cannot damage its settings.
- Choice for later: an unlocked image (honest, Ratspeak shows "unprovisioned"), or a locked image with a product and model code (looks like a real RNode, and Ratspeak then enforces that model's frequency and power limits). I recommend unlocked. A valid signature is not possible and not needed.

## 11. First build step: host code

Written, host only. No board, no flash.

| File | What |
|---|---|
| `examples/meshcore_rnode/RNodeKiss.h/.cpp` | RNode command layer. KISS parser, command table from section 2 plus `ROM_READ`, echo store. |
| `examples/meshcore_rnode/SizePolicy.h/.cpp` | The size policy of section 5, with your numbers. |
| `test/host/test_rnode_kiss.cpp`, `test/host/test_size_policy.cpp` | Unit tests. |
| `test/host/sha256_host.h` | SHA-256 for host tests only. |
| `test/host/rnode_kiss_stdio.cpp`, `test/host/rnode_accept_test.py` | Acceptance test against real Python Reticulum. |
| `scripts/run_rnode_host_tests.sh`, `scripts/run_rnode_accept_test.sh` | Runners. |

- [RUN] `scripts/run_rnode_host_tests.sh`: both unit test programs pass. Linux host.
- [RUN] `scripts/run_rnode_accept_test.sh`: the real `RNodeInterface` of Python Reticulum 1.6.2 detected the code, accepted firmware version 1.52, validated the radio settings and came online. Over a virtual serial port, with packets looped back.
- [RUN] In that test a 300 byte opportunistic packet and a 450 byte link message came back intact. A resource advertisement and a resource part were dropped.
- [RUN] Link ids are checked against values produced by Reticulum 1.6.2 itself, for one address, two addresses, and with and without the link MTU bytes.
- NOT_EXECUTED: on the Mac, over Bluetooth, against Columba, Sideband or Ratspeak, on any board. Ratspeak's startup is covered only by a unit test written from its source.
- [GUESS] Firmware version is reported as 1.52, the lowest the hosts accept. No host read so far needs more.

Choices made while writing, for you to overrule:

- Data from the app is dropped while the app has the "radio" off, as a real RNode would.
- Path requests: one per queried destination per minute, the gateway's number. You did not set one.
- The link table holds 16 links. The oldest is evicted.
- The test override turns off the announce and path request limits only. The resource block and the link budget stay on.
- An inbound packet with the IFAC bit is not handed to the app.
- The hourly air budget is left to the tunnel engine, which is not written yet.

### Gateway bug found on the way. Fix started by Gene as a separate task on 2026-12-03, not part of this commit.

- [RUN] `MeshCoreTunnel::link_id_preimage` in the gateway codec does not remove the three link MTU bytes that current Reticulum appends to a link request. Reticulum removes them before hashing ([Link.py](https://github.com/markqvist/Reticulum/blob/master/RNS/Link.py), `link_id_from_lr_packet`).
- [RUN] For the same request, the gateway code gives `a04bacbb...` and Reticulum 1.6.2 gives `c4574ed8...`. Without the three bytes both agree.
- [SRC] The gateway uses that id in two places in `MeshCoreInterface.cpp`: to pre-bind the link for unicast routing, and to register the link with PropPolicy.
- [GUESS] Effect: for links opened by current Reticulum clients, link packets are not routed unicast, and on the prop-only builds the link's data is dropped. [ND] on real gateways. The new SizePolicy has its own correct function and does not use the gateway's.

## 12. Second build step: tunnel engine, host only

| File | What |
|---|---|
| `examples/meshcore_rnode/TunnelEngine.h/.cpp` | The gateway tunnel without Reticulum: fragments, pacing, reassembly, `RNSBIND`, unicast with ACK and channel fallback, hourly air budget. |
| `test/host/test_tunnel_engine.cpp` | Unit tests against a fake mesh. |
| `test/host/rnode_pair_sim.cpp`, `test/host/rnode_pair_test.py`, `scripts/run_rnode_pair_test.sh` | Two simulated devices and two real Reticulum instances. |

What changed against the gateway's `MeshCoreInterface`, all [SRC] of the new file:

- Payload 96 bytes. 140 chars of text. Fits behind a node name of at most 18 chars. `TunnelEngine::fits_channel` checks it.
- Advertises itself as an edge (`E`), not a router.
- No announce or path request limits in the engine. `SizePolicy` owns them.
- No saved state. Peers come back through `RNSBIND_REQ` after boot. Routes are relearned from traffic.
- Tables are binary and capped: 8 peers, 64 routes, 8 partial packets, 64 fragments queued.
- Packet ids start at a random value. The gateway starts at 0, so a peer could discard the first packets after a quick reboot as repeats. [GUESS] That happens on gateways; not observed.
- After two lossy copies are merged, the older copy is freed at once.
- Link ids use the corrected rule.

Added to `SizePolicy`: an announce that answers a path request heard in the last 15 s passes once, outside both announce limits. Same rule as the gateway. Without it a peer that lost its path could not reach the app for up to five minutes. Yours to overrule.

Run and seen, Linux host:

- [RUN] `scripts/run_rnode_host_tests.sh`: three test programs pass.
- [RUN] `scripts/run_rnode_pair_test.sh`: two real Reticulum 1.6.2 instances, each attached to a simulated device over the RNode protocol, with a simulated mesh between the devices. All six steps passed:
  1. Path request out, announce back. The announce carried context `0x0B` and went through the path response rule.
  2. Opportunistic packet of 383 payload bytes (483 on the wire), delivered and proved.
  3. Link established. The app's own timeout was 13.5 s, as calculated in section 4.
  4. Link packet of 426 payload bytes (499 on the wire) echoed back.
  5. A 3000 byte resource: the advertisement was dropped five times (first try plus four retries), Reticulum then failed the resource. No resource reached the far side.
  6. The link still carried a packet afterwards and closed cleanly.
- [RUN] In that run the devices found each other by `RNSBIND` and sent 33 fragments unicast with no fallback.

What that run does not show:

- Timing. The simulated mesh has no loss, no repeaters, and fragment gaps of 0.3 s instead of 2.5 s or more. Whether a link comes up inside 13.5 s over real flood LoRa is still [ND].
- Interop with a real gateway. Both ends were the new engine. The fragment format is the gateway's codec, and the unit tests decode with it, but a gateway was not in the loop. NOT_EXECUTED.
- Bluetooth, phone apps, boards. NOT_EXECUTED.

Still to write for a first firmware: the mesh role (`BaseChatMesh` subclass that joins the channel and implements `TunnelLink`), the BLE byte stream for each platform, the build envs, the screen.

## 13. Third build step: board code for the T096

Written without a compiler. Since then: compiled in a cloud worker session at `22f157b` (flash 393,768 bytes, RAM 33,988 bytes static), then built, flashed and used on a T096 by Gene. Both as reported to me, not seen by me. See section 14.

| File | What |
|---|---|
| `examples/meshcore_rnode/RNodeMesh.h/.cpp` | MeshCore side. A small `BaseChatMesh` client: identity, radio, the tunnel channel, `TunnelLink`. One loop, no queues. |
| `examples/meshcore_rnode/RNodeBleNrf52.h/.cpp` | Bluetooth byte stream on Bluefruit: Nordic UART service, name `RNode MCxxxx`, passkey bonding. |
| `examples/meshcore_rnode/main.cpp` | Wires app, policy, engine, mesh and display together. |
| `variants/meshcore_rnode/platformio.ini` | Role section and the env `Heltec_t096_meshcore_rnode`. |
| `examples/meshcore_rnode/README.md` | Build and use. |

- [RUN] The parity gate passes. The env lives in a new file and extends `[Heltec_t096]`, so no upstream file is touched and the parity script is unchanged.
- [RUN] PlatformIO parses the config and resolves the new env, with the role's radio flags after the defaults.
- [RUN] Host tests still pass.
- [SRC] Bluefruit calls were checked against the library MeshCore pins ([meshcore-dev/Adafruit_nRF52_Arduino](https://github.com/meshcore-dev/Adafruit_nRF52_Arduino) at `d541301`): `BLEUart`, `BLESecurity`, `BLEConnection`.

Choices made, for you to overrule:

- Mesh node name `MCR-xxxx`, Bluetooth name `RNode MCxxxx`. Both suffixes come from the mesh public key, not from a hardware address.
- A new six digit passkey every boot, shown while no app is attached.
- The device sends no MeshCore advert. Gateways make it a contact from its `RNSBIND`.
- It auto-adds no contacts and repeats nothing.
- The LoRa front-end LNA is on. No prefs file, no CLI.
- The display stays on. The button toggles it.
- Not done yet: the 60 s pairing window and fixed passkey for screenless devices, Bluetooth firmware update, the ESP32 (V4) Bluetooth stream.

## 14. First bench results and the changes they led to (2026-12-03)

Reported by Gene and by his local session. I saw none of it myself.

- T096: flashed, paired from RatSpeak and Columba on iOS, apps stay online. It heard gateways. Messages crossed in both directions. Slow.
- Columba on iOS did not list the T096 until RatSpeak had paired it once. Cause not proven.
- V4: a Bluetooth layer for ESP32 was written in the local session (`RNodeBleEsp32`), built and flashed. Not tested on air when reported.
- Observed: all messages seemed to go on the channel, none unicast. And path requests seemed not to get out.

Three changes followed. All host tested, none run on a board yet.

### Unicast: route by transport node

- [SRC] The engine sent a packet unicast only when it had a route for the packet's destination. It learned such a route only from a packet for that destination arriving from a peer, in practice an announce, since boot. Routes are not saved.
- [GUESS] So when the app already knew a path from before the device booted, no announce crossed the tunnel, no route existed, and everything went on the channel. This fits what was seen. Not confirmed on the board.
- Change: a packet relayed by a gateway carries the gateway's Reticulum transport id in its first address. The engine now remembers which MeshCore peer that transport id belongs to. A packet the app addresses through that transport node goes unicast to that peer, even when the destination itself was never announced over the tunnel.
- [RUN] Unit test `test_route_by_transport_node`.
- Limit: this needs one relayed packet from the gateway since boot. Between two RNode devices with no gateway in the path, only an announce teaches the route, as before.

### Path requests: a burst of three, then one per minute

- [SRC] The policy allowed one path request per queried destination per minute, flat. The gateway does not: it lets a burst through first. Its own comment explains why: the answer is several fragments, losing one loses the answer, and the app asks again within seconds.
- [GUESS] That flat rule is why path requests "did not get out": the retries were dropped. The device log line would be `path request too soon`.
- Change: per queried destination, three may go at once, then one more per minute.
- [RUN] Unit test `test_path_request_limit`.
- [ND] Whether this is the whole cause. The hourly air budget also sheds path requests above 80%, and the announce cap of four per hour limits the answers an app can give.

### T1000-E and the fixed passkey

- [SRC] `variants/t1000-e`: nRF52840, LR1110 radio, no display, one button, one LED. Same flash and RAM as the T096.
- New env `t1000e_meshcore_rnode`. Passkey fixed at 123456. New phones can pair only for 60 s after a button press; the LED blinks meanwhile. Bonded phones reconnect at any time.
- [SRC] The Bluetooth stack gives no way to refuse a pairing up front with a fixed passkey, so a bond made while pairing is closed is removed and the link dropped. Real RNode firmware treats its own pairing rule the same way.
- [RUN] Compiled 2026-12-03 in Gene's local session: `t1000e_meshcore_rnode` RAM 31,356 B, flash 271,276 B (33.4%); the `_local` env with the channel key also builds and makes a UF2. NOT_EXECUTED on a board: not flashed. The pairing window in particular needs a bench test with a phone that has never paired.
- The window exists only in the nRF52 Bluetooth layer. The ESP32 layer does not have it.

### Review notes on the ESP32 Bluetooth layer, from reading only

1. [GUESS] After the V4 reboots, a bonded phone may not switch notifications on again, and the send loop waits for that switch. The device would then stay silent. Test: pair, power-cycle the V4, reconnect without pairing again.
2. [GUESS] Under load, notifications queued before congestion is reported can be dropped lower down, which tears the byte stream. Safer: wait for the stack's confirm event before sending the next one.
3. A small race when a new phone connects before the main loop has handled the last disconnect.

### T1000-E first flash: hang on the first identity save (2026-12-03)

- [RUN] Flashed over the RNode firmware it ran before. The device enumerated on USB, printed nothing, LED dark, on every boot.
- [RUN] Boot-step logging (`RNODE_BOOT_WAIT_SERIAL_MS`, local ini only) showed the stop: `identity generated, saving`, then nothing. Radio, seed and filesystem mount were fine. Loading the missing identity took a full second.
- Cause: the flash filesystem the old firmware left behind is readable but a write to it never returns. Each hung save also leaves an empty `/_main.id`, so a check for the file alone is not enough.
- Fix: after mounting, `main.cpp` tries to load the identity; if it does not load, the filesystem is formatted before first use. A board whose identity loads is never touched. This also drops the old firmware's Bluetooth bonds.
- [RUN] After the fix: formatted, identity `MCR-7c7c`, tunnel channel joined, `RNode MC7C7C` advertising, two tunnel peers learned within 43 s, status lines every 30 s.
- `halt()` now prints `HALTED` every 5 s and blinks the status LED fast, so a stopped device no longer looks switched off.
- NOT_EXECUTED: the pairing window with a phone.

### V4 bench test of the unicast and path request changes (2026-12-03)

The T096 could not be found, so the V4 took its place. Board: Heltec V4, `RNode MC8A67`, mesh name `MCR-8a67`, built from 6ba4ebe1. (A second V4 was flashed with the same build by mistake and is now `RNode MCDA4A`; Gene keeps it as is.)

- [RUN] Bonded reconnect after a reboot: the flash reboot was enough. Columba on iOS came back online 34 s after boot with no PIN. Review note 1 on the ESP32 layer (bonded phone does not switch notifications on again) did not happen here.
- [RUN] Unicast: one message to a contact behind a gateway. Status went from `direct=0` to `direct=2` (two fragments acknowledged by the peer), `fallback=0`, `peers=1`, `routes=9`. Columba showed the message delivered. The [GUESS] that everything went on the channel because no route existed is confirmed in practice: with the transport-node route, packets go unicast.
- [RUN] Path requests: Columba repeats a path request every 7–8 s. After the burst of three, the policy drops the repeats: 18 drops in the first 150 s (`path request too soon`). Working as designed, but most of the app's retries are refused. Open question whether one per minute is too slow for a first lookup.
- [RUN] Queue depth 6–9 for the first two minutes after connecting, draining to 2. That is where "slow" comes from: the app's start-up traffic (announces, path requests) queued behind the airtime pacing.
- NOT_EXECUTED: a power cycle on battery (the reboot tested was a reset over USB); notification congestion under a burst (review note 2).

