/*
 * RNodeMesh.cpp - see RNodeMesh.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include "RNodeMesh.h"

#define SEND_TIMEOUT_BASE_MILLIS        500
#define FLOOD_SEND_TIMEOUT_FACTOR       16.0f
#define DIRECT_SEND_PERHOP_FACTOR       6.0f
#define DIRECT_SEND_PERHOP_EXTRA_MILLIS 250

RNodeMesh::RNodeMesh(mesh::Radio& radio, mesh::RNG& rng, mesh::RTCClock& rtc, mesh::MeshTables& tables)
    : BaseChatMesh(radio, *new ArduinoMillis(), rng, rtc, *new StaticPoolPacketManager(16), tables) {
  memset(_echo_ring, 0, sizeof(_echo_ring));
  _echo_next = 0;
  _engine = NULL;
  _channel = NULL;
  _node_name[0] = 0;
  _self_pubkey_hex[0] = 0;
  _retry_text[0] = 0;
  _retry_ts = 0;
  _retry_at_ms = 0;
  _retry_left = 0;
  _refused = 0;
}

void RNodeMesh::begin(FILESYSTEM& fs) {
  BaseChatMesh::begin();

#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  IdentityStore store(fs, "");
#else
  IdentityStore store(fs, "/identity");
  store.begin();
#endif
#ifdef RNODE_BOOT_WAIT_SERIAL_MS
  Serial.println("[boot] identity load"); Serial.flush();
#endif
  if (!store.load("_main", self_id)) {
#ifdef RNODE_BOOT_WAIT_SERIAL_MS
    Serial.println("[boot] no identity, creating one from radio noise"); Serial.flush();
#endif
    self_id = radio_new_identity();
    int count = 0;
    while (count < 10 && (self_id.pub_key[0] == 0x00 || self_id.pub_key[0] == 0xFF)) {   // reserved id hashes
      self_id = radio_new_identity();
      count++;
    }
#ifdef RNODE_BOOT_WAIT_SERIAL_MS
    Serial.println("[boot] identity generated, saving"); Serial.flush();
#endif
    store.save("_main", self_id);
  }
#ifdef RNODE_BOOT_WAIT_SERIAL_MS
  Serial.println("[boot] identity ready"); Serial.flush();
#endif

  mesh::Utils::toHex(_self_pubkey_hex, self_id.pub_key, PUB_KEY_SIZE);
  for (char* p = _self_pubkey_hex; *p; p++) *p = tolower(*p);

  // Node name: short, unique per device, taken from the mesh identity (not
  // from any hardware address). Gateways show it as the tunnel peer name.
  snprintf(_node_name, sizeof(_node_name), "MCR-%02x%02x",
           self_id.pub_key[PUB_KEY_SIZE - 2], self_id.pub_key[PUB_KEY_SIZE - 1]);

  radio_driver.setParams(LORA_FREQ, LORA_BW, LORA_SF, LORA_CR);
  radio_driver.setTxPower(LORA_TX_POWER);
  Serial.printf("[radio] freq=%.3f bw=%.1f sf=%d cr=%d tx=%ddBm name='%s'\n",
                (double)LORA_FREQ, (double)LORA_BW, (int)LORA_SF, (int)LORA_CR,
                (int)LORA_TX_POWER, _node_name);

  if (RNODE_CHANNEL_PSK[0] == 0) {
    Serial.println("[ch] no channel key in this build: the tunnel is off (see platformio.local.ini)");
  } else {
    _channel = addChannel(RNODE_CHANNEL_NAME, RNODE_CHANNEL_PSK);
    if (_channel == NULL) Serial.println("[ch] FAILED to join the tunnel channel (bad key?)");
    else                  Serial.println("[ch] tunnel channel joined");
  }
}

void RNodeMesh::loop() {
  BaseChatMesh::loop();

  if (_retry_left > 0 && (int32_t)(millis() - _retry_at_ms) >= 0) {
    if (sendChannelNow(_retry_text, _retry_ts)) {
      _retry_left = 0;
    } else if (--_retry_left > 0) {
      _retry_at_ms = millis() + 400;
    }
  }
}

// ── TunnelLink ──────────────────────────────────────────────────────────────

bool RNodeMesh::sendChannelNow(const char* text, uint32_t timestamp) {
  noteOwnEcho(text);
  return sendGroupMessage(timestamp, _channel->channel, _node_name, text, strlen(text));
}

bool RNodeMesh::sendChannelText(const char* text, uint32_t timestamp) {
  if (_channel == NULL) return false;
  if (sendChannelNow(text, timestamp)) return true;

  // MeshCore said no (packet pool exhausted). A packet missing one fragment
  // is a dead packet, so try this one again shortly, a few times.
  _refused++;
  StrHelper::strncpy(_retry_text, text, sizeof(_retry_text));
  _retry_ts = timestamp;
  _retry_left = 3;
  _retry_at_ms = millis() + 400;
  return true;
}

bool RNodeMesh::sendDirectText(const uint8_t* pub_key, const char* text, uint32_t timestamp) {
  ContactInfo* c = lookupContactByPubKey(pub_key, PUB_KEY_SIZE);
  if (c == NULL) return false;                     // engine falls back to the channel
  uint32_t expected_ack, est_timeout;
  int rc = sendMessage(*c, timestamp, 0, text, expected_ack, est_timeout);
  if (rc == MSG_SEND_FAILED) { _refused++; return false; }
  return true;
}

// Contacts normally form only from a peer's advert. A contact created here is
// pathless: the first send is flood-routed, still peer-encrypted, and the ACK
// teaches the path.
bool RNodeMesh::ensureContact(const uint8_t* pub_key, const char* name) {
  if (lookupContactByPubKey(pub_key, PUB_KEY_SIZE) != NULL) return true;
  ContactInfo c;
  memset(&c, 0, sizeof(c));
  c.id = mesh::Identity(pub_key);
  StrHelper::strncpy(c.name, (name && name[0]) ? name : "rns-peer", sizeof(c.name));
  c.type = ADV_TYPE_CHAT;
  c.out_path_len = OUT_PATH_UNKNOWN;
  c.lastmod = getRTCClock()->getCurrentTime();
  return addContact(c);
}

uint32_t RNodeMesh::nowEpoch() {
  return getRTCClock()->getCurrentTime();
}

uint32_t RNodeMesh::channelFragAirtimeMs(size_t text_len) {
#if RNODE_TUNNEL_FLOOD
  // header + path + channel hash/MAC + timestamp/flags + name prefix + text
  size_t on_air = 2 + 1 + 3 + 5 + strlen(_node_name) + 2 + text_len;
  return _radio->getEstAirtimeFor((int)on_air);
#else
  return 0;
#endif
}

// ── from the mesh ───────────────────────────────────────────────────────────

void RNodeMesh::onChannelMessageRecv(const mesh::GroupChannel& channel, mesh::Packet* pkt, uint32_t timestamp, const char* text) {
  if (_channel == NULL || findChannelIdx(channel) != findChannelIdx(_channel->channel)) return;
  if (isOwnEcho(text)) return;
  if (_engine) _engine->on_channel_text(text, millis());
}

void RNodeMesh::onMessageRecv(const ContactInfo& contact, mesh::Packet* pkt, uint32_t sender_timestamp, const char* text) {
  if (_engine) _engine->on_contact_text(contact.id.pub_key, text, millis());
}

// MeshCore delivered a direct message we sent. The engine is waiting on this
// to choose between confirmed delivery and channel fallback.
ContactInfo* RNodeMesh::processAck(const uint8_t* data) {
  if (_engine) _engine->on_direct_ack();
  return NULL;
}

void RNodeMesh::sendFloodScoped(const mesh::GroupChannel& channel, mesh::Packet* pkt, uint32_t delay_millis) {
#if RNODE_TUNNEL_FLOOD
  sendFlood(pkt, delay_millis);
#else
  sendZeroHop(pkt, delay_millis);
#endif
}

void RNodeMesh::sendFloodScoped(const ContactInfo& recipient, mesh::Packet* pkt, uint32_t delay_millis) {
#if RNODE_TUNNEL_FLOOD
  sendFlood(pkt, delay_millis);
#else
  sendZeroHop(pkt, delay_millis);
#endif
}

uint32_t RNodeMesh::calcFloodTimeoutMillisFor(uint32_t pkt_airtime_millis) const {
  return SEND_TIMEOUT_BASE_MILLIS + (FLOOD_SEND_TIMEOUT_FACTOR * pkt_airtime_millis);
}

uint32_t RNodeMesh::calcDirectTimeoutMillisFor(uint32_t pkt_airtime_millis, uint8_t path_len) const {
  uint8_t path_hash_count = path_len & 63;
  return SEND_TIMEOUT_BASE_MILLIS +
         ((pkt_airtime_millis * DIRECT_SEND_PERHOP_FACTOR + DIRECT_SEND_PERHOP_EXTRA_MILLIS) *
          (path_hash_count + 1));
}

// ── own-echo guard ──────────────────────────────────────────────────────────

// The hash covers the fully formatted "<name>: <text>" line, since that is
// what comes back through onChannelMessageRecv.
void RNodeMesh::noteOwnEcho(const char* text) {
  uint32_t h = 2166136261u;
  for (const char* p = _node_name; *p; p++) { h = (h ^ (uint8_t)*p) * 16777619u; }
  h = (h ^ (uint8_t)':') * 16777619u;
  h = (h ^ (uint8_t)' ') * 16777619u;
  for (const char* p = text; *p; p++) { h = (h ^ (uint8_t)*p) * 16777619u; }
  _echo_ring[_echo_next] = h;
  _echo_next = (_echo_next + 1) % ECHO_RING_SIZE;
}

bool RNodeMesh::isOwnEcho(const char* text) {
  uint32_t h = 2166136261u;
  for (const char* p = text; *p; p++) { h = (h ^ (uint8_t)*p) * 16777619u; }
  for (uint8_t i = 0; i < ECHO_RING_SIZE; i++) {
    if (_echo_ring[i] == h) {
      _echo_ring[i] = 0;   // one-shot
      return true;
    }
  }
  return false;
}
