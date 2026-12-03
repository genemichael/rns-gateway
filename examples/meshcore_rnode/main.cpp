/*
 * MeshCore RNode - main program.
 *
 * To a Reticulum phone app this device is an RNode on Bluetooth LE. Each
 * Reticulum packet the app sends is checked by the size policy and carried
 * across a MeshCore network as tunnel fragments on one channel, in the
 * format the RNS gateways use. Packets rebuilt from the mesh go to the app.
 * The device runs no Reticulum and is not a transport.
 *
 *   app  <-BLE->  RNodeKiss  ->  SizePolicy  ->  TunnelEngine  <->  RNodeMesh  <-LoRa->  mesh
 *
 * See SCOPING.md in this folder.
 *
 * SPDX-License-Identifier: MIT
 */

// Pure headers first: they must not see Arduino / MeshCore macros.
#include "RNodeKiss.h"
#include "SizePolicy.h"
#include "TunnelEngine.h"

#include <Arduino.h>
#include <Mesh.h>

#if defined(NRF52_PLATFORM)
  #include <InternalFileSystem.h>
#elif defined(ESP32)
  #include <SPIFFS.h>
#endif

#include <helpers/ArduinoHelpers.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/IdentityStore.h>
#include <helpers/KeyValueStore.h>
#include <target.h>

#include "RNodeMesh.h"

#if defined(NRF52_PLATFORM)
  #include "RNodeBleNrf52.h"
#elif defined(ESP32)
  #include "RNodeBleEsp32.h"
#else
  #error "MeshCore RNode: no Bluetooth byte stream for this platform yet"
#endif

using namespace MeshCoreRNode;

#define FIRMWARE_ROLE "meshcore_rnode"

// Fragment payload. 96 bytes is 140 chars of text, which fits a MeshCore
// channel message behind a node name of up to 18 chars.
#ifndef RNODE_PAYLOAD_SIZE
  #define RNODE_PAYLOAD_SIZE 96
#endif

// Bytes handed to the radio per rolling hour, framing included. 0 = no limit.
#ifndef RNODE_AIR_BUDGET_KB_H
  #define RNODE_AIR_BUDGET_KB_H 60
#endif

// TEST ONLY. Set to 1 from platformio.local.ini to lift the announce and
// path-request limits on the bench. Must never be set in a tracked env.
#ifndef RNODE_TEST_NO_RATE_LIMITS
  #define RNODE_TEST_NO_RATE_LIMITS 0
#endif

// Devices without a display cannot show a passkey. Their env sets a fixed
// one (RNODE_BLE_FIXED_PIN) that is printed in the package. A fixed passkey
// is known to everyone, so new phones may pair only for RNODE_PAIR_WINDOW_S
// seconds after the user button is pressed. Bonded phones always reconnect.
#ifndef RNODE_PAIR_WINDOW_S
  #define RNODE_PAIR_WINDOW_S 60
#endif
#ifndef USER_BTN_PRESSED
  #define USER_BTN_PRESSED LOW
#endif

/* ------------------------------------------------------------------------------------ */

// The board keeps its LoRa front-end LNA setting in a key/value store that
// other roles back with their prefs file. This role has no prefs file: the
// LNA is simply on, which is those roles' default.
class FixedBoardPrefs : public KeyValueStore {
public:
  bool getByKey(const char* key, char* value, size_t max_len) override {
    if (strcmp(key, "fem_rxgain") == 0 && max_len >= 2) { strcpy(value, "1"); return true; }
    return false;
  }
};

static void sha256_fn(const uint8_t* data, size_t len, uint8_t out[32]) {
  mesh::Utils::sha256(out, 32, data, (int)len);
}

static StdRNG fast_rng;
static SimpleMeshTables tables;
static FixedBoardPrefs board_prefs;
static RNodeMesh the_mesh(radio_driver, fast_rng, rtc_clock, tables);

// What the app is told this device is. The platform byte must be honest:
// the hosts change their timing on it.
static RNodeKiss::Identity kiss_identity() {
  RNodeKiss::Identity id;
#if defined(NRF52_PLATFORM)
  id.platform = Kiss::PLATFORM_NRF52;
  id.mcu      = Kiss::MCU_NRF52;
#else
  id.platform = Kiss::PLATFORM_ESP32;
  id.mcu      = Kiss::MCU_ESP32;
#endif
  return id;
}

static RNodeKiss   kiss(kiss_identity());
static SizePolicy* policy = nullptr;
static TunnelEngine* engine = nullptr;
static RNodeBle    ble;

static char     ble_name[24];
static uint32_t ble_passkey = 0;
static uint32_t next_status_ms = 0;
static uint32_t next_draw_ms = 0;
static uint32_t dropped_no_app = 0;      // packets from the mesh with no app attached
static uint32_t send_refused = 0;        // packets the engine would not queue

// Bench aid: with RNODE_BOOT_WAIT_SERIAL_MS set, setup waits that long for a
// USB serial host and logs each step, so a stop during boot is visible.
#ifdef RNODE_BOOT_WAIT_SERIAL_MS
  #define BOOT_STEP(msg) do { Serial.printf("[boot] %lu ms: %s\n", (unsigned long)millis(), msg); Serial.flush(); } while (0)
#else
  #define BOOT_STEP(msg) do { } while (0)
#endif

static void halt() {
  Serial.println("[rnode] HALTED");
  while (1) {
#ifdef PIN_STATUS_LED
    // Fast blink: setup stopped. Without this a halted board looks switched off.
    digitalWrite(PIN_STATUS_LED, (millis() / 100) & 1);
#endif
    delay(10);
    static uint32_t next_ms = 0;
    if ((int32_t)(millis() - next_ms) >= 0) { Serial.println("[rnode] HALTED"); next_ms = millis() + 5000; }
  }
}

static uint32_t random32() {
  uint8_t b[4];
  fast_rng.random(b, 4);
  return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

/* ------------------------------------ display ---------------------------------------- */

#ifdef DISPLAY_CLASS
static bool display_ok = false;

static void draw() {
  if (!display_ok || !display.isOn()) return;
  char tmp[48];
  display.startFrame();
  display.setTextSize(1);
  display.setColor(UIColor::primary_txt);

  display.setCursor(0, 0);
  display.print(ble_name);

  // Line 2: who is attached. The passkey is shown only while nobody is.
  display.setCursor(0, 11);
  if (!ble.connected())        snprintf(tmp, sizeof(tmp), "Pair PIN %06lu", (unsigned long)ble_passkey);
  else if (!kiss.radio_on())   snprintf(tmp, sizeof(tmp), "App connected");
  else                         snprintf(tmp, sizeof(tmp), "App online");
  display.print(tmp);

  // Line 3: the REAL radio settings. The app is told whatever it asked for.
  display.setCursor(0, 22);
  snprintf(tmp, sizeof(tmp), "%.3f SF%d BW%.1f", (double)LORA_FREQ, (int)LORA_SF, (double)LORA_BW);
  display.print(tmp);

  display.setCursor(0, 33);
  if (!the_mesh.channelJoined()) snprintf(tmp, sizeof(tmp), "NO CHANNEL KEY");
  else snprintf(tmp, sizeof(tmp), "peers %u  q %u", (unsigned)engine->peer_count(), (unsigned)engine->outq_depth());
  display.print(tmp);

  display.setCursor(0, 44);
  snprintf(tmp, sizeof(tmp), "tx %lu rx %lu", (unsigned long)engine->tx_packets(), (unsigned long)engine->rx_packets());
  display.print(tmp);

  // Last line: the only feedback a dropped packet ever gets.
  display.setCursor(0, 55);
  if (policy->dropped_total() == 0) snprintf(tmp, sizeof(tmp), "no drops");
  else snprintf(tmp, sizeof(tmp), "drop %lu: %s", (unsigned long)policy->dropped_total(),
                SizePolicy::reason_text(policy->last_drop()));
  display.print(tmp);

  display.endFrame();
}
#endif

/* ------------------------------------- setup ----------------------------------------- */

void setup() {
  Serial.begin(115200);
#ifdef RNODE_BOOT_WAIT_SERIAL_MS
  { uint32_t t0 = millis(); while (!Serial && (millis() - t0) < (uint32_t)RNODE_BOOT_WAIT_SERIAL_MS) delay(10); }
#endif
  BOOT_STEP("serial up");

  board.begin();
  BOOT_STEP("board up");

#ifdef DISPLAY_CLASS
  display_ok = display.begin();
  if (display_ok) {
    display.turnOn();
    display.startFrame();
    display.setCursor(0, 0);
    display.print("MeshCore RNode...");
    display.endFrame();
  }
  user_btn.begin();
#endif

  BOOT_STEP("radio init");
  if (!radio_init()) { Serial.println("[rnode] radio init failed"); halt(); }
  BOOT_STEP("radio up");
  BOOT_STEP("rng seed");
  fast_rng.begin(radio_driver.getRngSeed());
  BOOT_STEP("rng seeded");

#if defined(NRF52_PLATFORM)
  BOOT_STEP("filesystem mount");
  InternalFS.begin();
  BOOT_STEP("filesystem mounted");
  // A board that ran other firmware before (seen: a T1000-E that was an RNode)
  // can hold a filesystem this code reads but never finishes writing to: the
  // first identity save then does not return and the device hangs on every
  // boot, leaving an empty identity file behind each time. Without a readable
  // identity of ours on it, nothing on it is ours, so start from an empty
  // filesystem. A board whose identity loads is never touched.
  bool have_identity = false;
  {
    mesh::LocalIdentity probe;
    IdentityStore probe_store(InternalFS, "");
    have_identity = probe_store.load("_main", probe);
  }
  if (!have_identity) {
    Serial.println("[rnode] no readable identity on flash: formatting the filesystem for first use");
    InternalFS.format();
    BOOT_STEP("filesystem formatted");
  }
  the_mesh.begin(InternalFS);
#elif defined(ESP32)
  SPIFFS.begin(true);
  the_mesh.begin(SPIFFS);
#endif
  board.attachDynamicPrefs(&board_prefs);
  BOOT_STEP("mesh up");

  SizePolicy::Config pcfg;                   // Gene's numbers are the defaults
  pcfg.rate_limits_off = (RNODE_TEST_NO_RATE_LIMITS != 0);
  policy = new SizePolicy(sha256_fn, pcfg);

  TunnelEngine::Config ecfg;
  ecfg.payload_size = RNODE_PAYLOAD_SIZE;
  ecfg.air_budget_bytes_h = (uint32_t)RNODE_AIR_BUDGET_KB_H * 1024UL;
  ecfg.seed = random32();
  engine = new TunnelEngine(the_mesh, sha256_fn, ecfg);
  the_mesh.setEngine(engine);

  if (!TunnelEngine::fits_channel(ecfg.payload_size, strlen(the_mesh.nodeName()))) {
    // Would be silently truncated by MeshCore and arrive corrupt. Refuse to run.
    Serial.println("[tunnel] fragment text does not fit a channel message: tunnel off");
  } else if (the_mesh.channelJoined()) {
    engine->start(millis());
  }

  // Bluetooth name: apps look for the "RNode " prefix. The suffix comes from
  // the mesh identity, not from a hardware address.
  const uint8_t* pk = the_mesh.selfPubKey();
  snprintf(ble_name, sizeof(ble_name), "RNode MC%02X%02X", pk[PUB_KEY_SIZE - 2], pk[PUB_KEY_SIZE - 1]);
  // A fresh six digit passkey every boot, shown on the display. A phone that
  // has bonded once reconnects without it.
#ifdef RNODE_BLE_FIXED_PIN
  ble_passkey = (uint32_t)RNODE_BLE_FIXED_PIN;
#else
  ble_passkey = 100000UL + (random32() % 900000UL);
#endif
  BOOT_STEP("bluetooth init");
  ble.begin(ble_name, ble_passkey);
#if defined(RNODE_BLE_FIXED_PIN) && defined(NRF52_PLATFORM)
  ble.setPairingAllowed(false);              // opens on a button press, see loop()
#endif
  ble.startAdvertising();

  Serial.printf("[rnode] %s  mesh name '%s'  tunnel %s  flood %d  payload %d%s\n",
                ble_name, the_mesh.nodeName(), the_mesh.channelJoined() ? "on" : "OFF",
                (int)RNODE_TUNNEL_FLOOD, (int)RNODE_PAYLOAD_SIZE,
                RNODE_TEST_NO_RATE_LIMITS ? "  ** TEST BUILD: rate limits off **" : "");

  board.onBootComplete();
  BOOT_STEP("setup done");
}

/* -------------------------------------- loop ----------------------------------------- */

static void from_app(uint32_t now) {
  uint8_t buf[256];
  size_t n = ble.read(buf, sizeof(buf));
  if (n == 0) return;

  std::vector<uint8_t> replies;
  std::vector<std::vector<uint8_t>> packets;
  kiss.feed(buf, n, replies, packets);
  if (!replies.empty()) ble.write(replies.data(), replies.size());

  for (const auto& p : packets) {
    SizePolicy::Decision d = policy->check_outgoing(p.data(), p.size(), now);
    if (d.verdict == SizePolicy::DROP) {
      Serial.printf("[policy] dropped %s %u bytes: %s\n", MeshCoreTunnel::packet_kind(p[0]),
                    (unsigned)p.size(), SizePolicy::reason_text(d.reason));
      continue;
    }
    if (engine->send_packet(p.data(), p.size(), now) != TunnelEngine::SEND_QUEUED) send_refused++;
  }
}

static void to_app(uint32_t now) {
  std::vector<uint8_t> p;
  while (engine->pop_received(p)) {
    if (policy->check_incoming(p.data(), p.size(), now).verdict != SizePolicy::ALLOW) continue;
    if (!ble.connected() || !kiss.radio_on()) { dropped_no_app++; continue; }
    std::vector<uint8_t> framed;
    RNodeKiss::frame_data(p.data(), p.size(), framed);
    ble.write(framed.data(), framed.size());
  }
}

void loop() {
  the_mesh.loop();
  rtc_clock.tick();
  board.loop();

  uint32_t now = millis();

  if (ble.takeDisconnect()) kiss.reset();    // the next app starts from a clean handshake

#if defined(RNODE_BLE_FIXED_PIN) && defined(NRF52_PLATFORM) && defined(PIN_USER_BTN) && !defined(DISPLAY_CLASS)
  // Pairing window for fixed-passkey devices. The status LED blinks while it is open.
  static uint32_t pair_until_ms = 0;
  if (digitalRead(PIN_USER_BTN) == USER_BTN_PRESSED) {
    pair_until_ms = now + (uint32_t)RNODE_PAIR_WINDOW_S * 1000UL;
    if (pair_until_ms == 0) pair_until_ms = 1;
    ble.setPairingAllowed(true);
  } else if (pair_until_ms != 0 && (int32_t)(now - pair_until_ms) >= 0) {
    pair_until_ms = 0;
    ble.setPairingAllowed(false);
  }
  #ifdef PIN_STATUS_LED
  digitalWrite(PIN_STATUS_LED, (pair_until_ms != 0 && ((now / 250) & 1)) ? HIGH : LOW);
  #endif
#endif
  from_app(now);
  engine->loop(now);
  to_app(now);
  ble.loop();

#ifdef DISPLAY_CLASS
  if (user_btn.check() == BUTTON_EVENT_CLICK) {
    if (display.isOn()) display.turnOff(); else display.turnOn();
    next_draw_ms = now;
  }
  if ((int32_t)(now - next_draw_ms) >= 0) {
    draw();
    next_draw_ms = now + 1000;
  }
#endif

  if ((int32_t)(now - next_status_ms) >= 0) {
    next_status_ms = now + 30000;
    Serial.printf("[rnode] app=%d online=%d peers=%u routes=%u q=%u tx=%lu rx=%lu direct=%lu fallback=%lu "
                  "air_h=%lu shed=%lu drops=%lu refused=%lu no_app=%lu\n",
                  ble.connected() ? 1 : 0, kiss.radio_on() ? 1 : 0,
                  (unsigned)engine->peer_count(), (unsigned)engine->route_count(), (unsigned)engine->outq_depth(),
                  (unsigned long)engine->tx_packets(), (unsigned long)engine->rx_packets(),
                  (unsigned long)engine->direct_tx(), (unsigned long)engine->direct_fallbacks(),
                  (unsigned long)engine->air_bytes_hour(), (unsigned long)engine->air_shed(),
                  (unsigned long)policy->dropped_total(), (unsigned long)(send_refused + the_mesh.sendRefused()),
                  (unsigned long)dropped_no_app);
  }
}
