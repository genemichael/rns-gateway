# MeshCore RNode

A device that looks like an RNode to a Reticulum phone app over Bluetooth LE,
and carries each Reticulum packet across a MeshCore network as tunnel
fragments on one channel, in the format the RNS gateways use.

Design, sources and test results: [SCOPING.md](SCOPING.md).

## Status

Board code for the Heltec T096 is written. It has been compiled by nobody yet
and has run on no board. Treat every line of it as NOT_EXECUTED until a build
and a bench test say otherwise.

## Host tests (no hardware)

    ./scripts/run_rnode_host_tests.sh
    ./scripts/run_rnode_accept_test.sh     # needs: pip install rns
    ./scripts/run_rnode_pair_test.sh       # needs: pip install rns

## Build for the Heltec T096

The tracked env has no channel key, so it builds but does not join a tunnel:

    pio run -e Heltec_t096_meshcore_rnode

To join your tunnel channel, add an env to `platformio.local.ini` (gitignored,
never commit it). The key is base64, as the MeshCore app shares a channel:

    [env:Heltec_t096_meshcore_rnode_local]
    extends = env:Heltec_t096_meshcore_rnode
    build_flags =
      ${env:Heltec_t096_meshcore_rnode.build_flags}
      -D RNODE_CHANNEL_NAME='"your channel name"'
      -D RNODE_CHANNEL_PSK='"your base64 channel key"'

    pio run -e Heltec_t096_meshcore_rnode_local

Optional flags for that local env:

| Flag | Default | Meaning |
|---|---|---|
| `RNODE_TUNNEL_FLOOD` | 1 | 1 = through repeaters, 0 = zero hop |
| `RNODE_PAYLOAD_SIZE` | 96 | packet bytes per fragment |
| `RNODE_AIR_BUDGET_KB_H` | 60 | kilobytes on air per hour, 0 = no limit |
| `RNODE_TEST_NO_RATE_LIMITS` | 0 | 1 lifts announce and path request limits. Bench only. |

## Build for the Heltec V4

Same steps with the V4 env names: `Heltec_v4_meshcore_rnode` (tracked, no
key) and a `Heltec_v4_meshcore_rnode_local` env in `platformio.local.ini`
that extends it with the same two channel flags. Bluetooth on the V4 is the
ESP32 Bluedroid stack (`RNodeBleEsp32.cpp`); it builds, and has not yet run
on a board.

    pio run -e Heltec_v4_meshcore_rnode_local -t upload

## Using it

- The display shows the Bluetooth name (`RNode MCxxxx`) and a six digit pairing
  PIN. The PIN changes on every boot. A phone that has bonded reconnects
  without it.
- In the app, add an RNode interface over Bluetooth LE and pick the device.
- The radio settings you enter in the app are accepted and ignored. The device
  always uses the MeshCore settings shown on its display.
- Leave the interface's network name and passphrase (IFAC) empty.
- Messages that fit one Reticulum packet pass. Anything that needs a resource
  transfer (long messages, attachments) is dropped. The app shows it as failed
  after a while, with no reason. The display's last line shows the drop.
- The button turns the display on and off.
