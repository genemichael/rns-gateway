/*
 * RNodeMesh.h - the MeshCore side of a MeshCore RNode.
 *
 * A small BaseChatMesh client. It owns the radio and the mesh identity, joins
 * the one tunnel channel, and implements TunnelLink so TunnelEngine can send
 * and receive tunnel texts. Everything runs on the main loop: there is no
 * second task and no queue, unlike the gateway's MyMesh.
 *
 * Not a repeater, not a transport: it forwards nothing and auto-adds no
 * contacts. Its only contacts are tunnel peers learned from RNSBIND.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Pure headers first: they must not see Arduino / MeshCore macros.
#include "TunnelEngine.h"

#include <Arduino.h>
#include <Mesh.h>
#include <target.h>

#include <helpers/ArduinoHelpers.h>
#include <helpers/BaseChatMesh.h>
#include <helpers/IdentityStore.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/StaticPoolPacketManager.h>
#include <helpers/TxtDataHelpers.h>

// No silent defaults for the radio. Wrong LoRa settings are not an error at
// runtime, the node simply never hears the mesh.
#if !defined(LORA_FREQ) || !defined(LORA_BW) || !defined(LORA_SF) || !defined(LORA_CR)
  #error "LORA_FREQ / LORA_BW / LORA_SF / LORA_CR must be set by the build env. See variants/meshcore_rnode/platformio.ini."
#endif
#ifndef LORA_TX_POWER
  #define LORA_TX_POWER 20
#endif

// The MeshCore channel the tunnel runs on. Name and key come from
// platformio.local.ini (gitignored), never from a tracked file. The key is
// base64, as the MeshCore phone app shares it.
#ifndef RNODE_CHANNEL_NAME
  #define RNODE_CHANNEL_NAME ""
#endif
#ifndef RNODE_CHANNEL_PSK
  #define RNODE_CHANNEL_PSK ""
#endif

// 1 = tunnel texts are flood-routed through repeaters. 0 = zero hop.
#ifndef RNODE_TUNNEL_FLOOD
  #define RNODE_TUNNEL_FLOOD 1
#endif

class RNodeMesh : public BaseChatMesh, public MeshCoreRNode::TunnelLink {
public:
  RNodeMesh(mesh::Radio& radio, mesh::RNG& rng, mesh::RTCClock& rtc, mesh::MeshTables& tables);

  // Loads or creates the mesh identity, sets the radio, joins the channel.
  void begin(FILESYSTEM& fs);
  void loop();

  // The engine that receives tunnel texts and delivery ACKs. Set before loop().
  void setEngine(MeshCoreRNode::TunnelEngine* engine) { _engine = engine; }

  const char* nodeName() const { return _node_name; }
  bool channelJoined() const { return _channel != NULL; }
  const uint8_t* selfPubKey() const { return self_id.pub_key; }
  uint32_t sendRefused() const { return _refused; }

  // TunnelLink
  bool sendChannelText(const char* text, uint32_t timestamp) override;
  bool sendDirectText(const uint8_t* pub_key, const char* text, uint32_t timestamp) override;
  bool ensureContact(const uint8_t* pub_key, const char* name) override;
  const char* selfPubKeyHex() override { return _self_pubkey_hex; }
  uint32_t nowEpoch() override;
  uint32_t channelFragAirtimeMs(size_t text_len) override;

protected:
  // BaseChatMesh
  bool isAutoAddEnabled() const override { return false; }   // contacts come from RNSBIND only
  void onDiscoveredContact(ContactInfo& contact, bool is_new, uint8_t path_len, const uint8_t* path) override { }
  ContactInfo* processAck(const uint8_t* data) override;
  void onContactPathUpdated(const ContactInfo& contact) override { }
  void onMessageRecv(const ContactInfo& contact, mesh::Packet* pkt, uint32_t sender_timestamp, const char* text) override;
  void onCommandDataRecv(const ContactInfo& contact, mesh::Packet* pkt, uint32_t sender_timestamp, const char* text) override { }
  void onCLICommandRecv(const ContactInfo& contact, mesh::Packet* pkt, uint32_t sender_timestamp, const char* text, char* reply) override { }
  void onSignedMessageRecv(const ContactInfo& contact, mesh::Packet* pkt, uint32_t sender_timestamp, const uint8_t* sender_prefix, const char* text) override { }
  void onChannelMessageRecv(const mesh::GroupChannel& channel, mesh::Packet* pkt, uint32_t timestamp, const char* text) override;
  uint8_t onContactRequest(const ContactInfo& contact, uint32_t sender_timestamp, const uint8_t* data, uint8_t len, uint8_t* reply) override { return 0; }
  void onContactResponse(const ContactInfo& contact, const uint8_t* data, uint8_t len) override { }
  uint32_t calcFloodTimeoutMillisFor(uint32_t pkt_airtime_millis) const override;
  uint32_t calcDirectTimeoutMillisFor(uint32_t pkt_airtime_millis, uint8_t path_len) const override;
  void onSendTimeout() override { }
  void sendFloodScoped(const mesh::GroupChannel& channel, mesh::Packet* pkt, uint32_t delay_millis = 0) override;
  void sendFloodScoped(const ContactInfo& recipient, mesh::Packet* pkt, uint32_t delay_millis = 0) override;

private:
  // MeshCore can hand our own channel transmission back through
  // onChannelMessageRecv. A tunnel fragment fed back in would corrupt
  // reassembly, so remember what was sent and drop the loopback.
  static const uint8_t ECHO_RING_SIZE = 12;
  uint32_t _echo_ring[ECHO_RING_SIZE];
  uint8_t  _echo_next;
  void noteOwnEcho(const char* text);
  bool isOwnEcho(const char* text);
  bool sendChannelNow(const char* text, uint32_t timestamp);

  MeshCoreRNode::TunnelEngine* _engine;
  ChannelDetails* _channel;
  char _node_name[20];                          // "<name>: " + 140 chars must fit 160
  char _self_pubkey_hex[PUB_KEY_SIZE * 2 + 1];

  // One channel text MeshCore refused (packet pool empty), retried a few times.
  char     _retry_text[MeshCoreRNode::MC_MAX_TEXT + 1];
  uint32_t _retry_ts;
  uint32_t _retry_at_ms;
  uint8_t  _retry_left;
  uint32_t _refused;
};
