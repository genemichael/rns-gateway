/*
 * TunnelEngine.h - Reticulum packets over a MeshCore channel, without Reticulum.
 *
 * A port of the gateway's MeshCoreInterface (examples/rns_gateway) with every
 * Reticulum, Arduino and filesystem dependency removed, so a device that runs
 * no Reticulum stack can speak the same tunnel:
 *
 *   "RNS:" + base64url( [frag_idx:1][pkt_id:4 BE][frag_total:1] + payload )
 *
 * Wire-compatible with the gateways: same fragment format (MeshCoreTunnelCodec),
 * same RNSBIND / RNSBIND_REQ discovery, same unicast-with-ACK routing with
 * channel fallback, same reassembly rules including completion of a packet
 * from two lossy copies.
 *
 * What is deliberately NOT here, compared with the gateway:
 *   - announce / path-request rate limits and the cross-gateway dedup. This
 *     device carries one app's own traffic; SizePolicy owns those limits.
 *   - persistence. Peers are rediscovered by RNSBIND_REQ within seconds of
 *     boot and routes are relearned from traffic.
 *   - hex-string tables. Keys are binary and every table is small and capped,
 *     because one target has 235 KB of RAM and no PSRAM.
 *
 * Pure logic. Time is passed in, SHA-256 is injected, the mesh is reached
 * through TunnelLink. Host-testable: ./scripts/run_rnode_host_tests.sh
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MESHCORE_RNODE_TUNNEL_ENGINE_H
#define MESHCORE_RNODE_TUNNEL_ENGINE_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "MeshCoreTunnelCodec.h"

namespace MeshCoreRNode {

static constexpr size_t MC_PUBKEY_LEN = 32;    // MeshCore PUB_KEY_SIZE
static constexpr size_t MC_MAX_TEXT   = 160;   // BaseChatMesh MAX_TEXT_LEN

// The mesh side, as the tunnel needs it. Same four operations as the gateway's
// MeshCoreLink, restated without Arduino.h so this header builds on a host.
class TunnelLink {
public:
    virtual ~TunnelLink() {}
    // Broadcast one text on the tunnel channel. MeshCore prepends "<name>: ".
    virtual bool sendChannelText(const char* text, uint32_t timestamp) = 0;
    // Unicast one text to a MeshCore contact. False if the contact is unknown.
    virtual bool sendDirectText(const uint8_t* pub_key, const char* text, uint32_t timestamp) = 0;
    // Make sure a MeshCore contact exists for this peer.
    virtual bool ensureContact(const uint8_t* pub_key, const char* name) = 0;
    // Our MeshCore public key, 64 lowercase hex chars; empty until loaded.
    virtual const char* selfPubKeyHex() = 0;
    // Seconds since epoch, or 0 if the clock is unset.
    virtual uint32_t nowEpoch() = 0;
    // On-air ms of one channel text of this length; 0 in zero-hop mode.
    virtual uint32_t channelFragAirtimeMs(size_t text_len) = 0;
};

class TunnelEngine {
public:
    typedef void (*Sha256Fn)(const uint8_t* data, size_t len, uint8_t out[32]);

    struct Config {
        uint16_t payload_size         = 96;      // bytes of packet per fragment
        uint32_t fragment_delay_ms    = 2500;    // between CHANNEL fragments (zero-hop)
        uint8_t  flood_gap_airtimes   = 12;      // flood: gap in fragment airtimes
        uint32_t direct_frag_delay_ms = 500;     // between DIRECT fragments
        uint32_t fragment_timeout_ms  = 300000;  // drop a partial packet after this
        uint32_t dedup_ttl_ms         = 30000;

        bool     allow_direct             = true;
        bool     can_route                = false;   // advertise E (edge): not a transport
        uint32_t direct_ack_timeout_ms    = 4000;
        uint8_t  direct_attempts          = 2;       // DIRECT tries before channel fallback
        uint32_t peer_ttl_ms              = 86400000;

        size_t   max_outq     = 64;    // fragments
        size_t   max_assembly = 8;     // partial packets
        size_t   max_rx       = 8;     // reassembled packets waiting for the app

        // Hard ceiling on bytes handed to the radio per rolling hour, framing
        // included (0 = unlimited). Announces and path requests are shed above
        // 80% of it; everything is shed at 100%. Same rule as the gateway.
        uint32_t air_budget_bytes_h = 60 * 1024;

        uint32_t seed = 0x1234ABCD;    // for packet ids and bind backoff; set from a hardware RNG
    };

    enum SendResult {
        SEND_QUEUED = 0,
        SEND_OFFLINE,        // not started
        SEND_EMPTY,
        SEND_TOO_LARGE,      // would need more than 255 fragments
        SEND_QUEUE_FULL,
        SEND_AIR_BUDGET
    };

    TunnelEngine(TunnelLink& link, Sha256Fn sha256, const Config& cfg);

    void start(uint32_t now_ms);
    void stop();
    void loop(uint32_t now_ms);

    // A Reticulum packet from the app, already passed by SizePolicy.
    SendResult send_packet(const uint8_t* data, size_t len, uint32_t now_ms);

    // From the mesh role. 'text' is a whole channel message, "<sender>: <body>".
    void on_channel_text(const char* text, uint32_t now_ms);
    // A direct (contact) message. 'pub_key' is MC_PUBKEY_LEN bytes.
    void on_contact_text(const uint8_t* pub_key, const char* text, uint32_t now_ms);
    // MeshCore confirmed delivery of the in-flight direct fragment.
    void on_direct_ack();

    // Reassembled packets, oldest first. False when none are waiting.
    bool pop_received(std::vector<uint8_t>& out);

    // Length of the text one full fragment produces, and whether it fits a
    // MeshCore channel message behind a node name of the given length.
    static size_t fragment_text_len(uint16_t payload_size);
    static bool   fits_channel(uint16_t payload_size, size_t node_name_len);

    // Diagnostics.
    size_t   outq_depth()       const { return _outq.size(); }
    size_t   peer_count()       const { return _peers.size(); }
    size_t   route_count()      const { return _routes.size(); }
    size_t   assembly_count()   const { return _assembly.size(); }
    uint32_t tx_packets()       const { return _tx_packets; }
    uint32_t rx_packets()       const { return _rx_packets; }
    uint32_t rx_dropped()       const { return _rx_dropped; }
    uint32_t direct_tx()        const { return _direct_tx; }
    uint32_t direct_fallbacks() const { return _direct_fallbacks; }
    uint32_t bind_tx()          const { return _bind_tx; }
    uint32_t bind_rx()          const { return _bind_rx; }
    uint32_t air_bytes_hour()   const { return _air_bytes_window; }
    uint32_t air_bytes_total()  const { return _air_bytes_total; }
    uint32_t air_shed()         const { return _air_shed; }

    // Peer i (0-based) for status displays. False past the end.
    bool peer_info(size_t i, char* name, size_t name_len, bool& can_route,
                   uint32_t& last_seen_ms) const {
        if (i >= _peers.size() || name == nullptr || name_len == 0) return false;
        const Peer& p = _peers[i];
        size_t n = p.name.size() < name_len - 1 ? p.name.size() : name_len - 1;
        p.name.copy(name, n);
        name[n] = 0;
        can_route = p.can_route;
        last_seen_ms = p.last_seen_ms;
        return true;
    }

    static const size_t MAX_PEERS  = 8;
    static const size_t MAX_ROUTES = 64;
    static const size_t MAX_SEEN   = 64;

    static const uint32_t BIND_SETTLE_MS      = 5000;
    static const uint32_t BIND_RESP_WINDOW_MS = 60000;
    static const uint32_t BIND_HEARTBEAT_MS   = 3600000;
    static const uint32_t BIND_BACKOFF_MIN_MS = 3000;
    static const uint32_t BIND_BACKOFF_MAX_MS = 15000;
    static const int      BIND_MAX_RETRIES    = 3;

private:
    enum TxMode { TX_CHANNEL, TX_DIRECT };
    struct OutFrag {
        TxMode      mode;
        uint8_t     target[MC_PUBKEY_LEN];
        std::string text;
        bool        discovery;       // RNSBIND text, not a packet fragment
    };
    enum TxState { TXS_IDLE, TXS_AWAIT_ACK };

    struct Peer {
        std::string name;
        uint8_t     key[MC_PUBKEY_LEN];
        bool        can_route;
        uint32_t    last_seen_ms;
        uint32_t    id;              // stable handle for routes
    };
    struct Route {
        uint8_t  token[MeshCoreTunnel::RNS_DST_LEN];
        uint32_t peer_id;
        uint32_t seq;
    };
    struct Asm {
        uint8_t  total;
        uint32_t ts;
        std::map<uint8_t, std::vector<uint8_t>> frags;
    };

    void process_outq(uint32_t now);
    void direct_fallback(uint32_t now);
    uint32_t sender_ts(uint32_t now) const;

    void send_bind(bool is_req);
    void bind_step(uint32_t now);
    void handle_bind(const MeshCoreTunnel::BindMsg& b, uint32_t now);

    Peer* peer_by_name(const std::string& name);
    Peer* peer_by_key(const uint8_t* key);
    Peer* peer_by_id(uint32_t id);
    void  drop_peer(size_t idx);
    void  set_route(const uint8_t* token, uint32_t peer_id);
    const Route* find_route(const uint8_t* token) const;

    void process_fragment(const std::string& text, const std::string& sender,
                          const Peer* direct_from, uint32_t now);
    void learn(const std::vector<uint8_t>& full, const std::string& sender,
               const Peer* direct_from);
    void cleanup(uint32_t now);

    void note_air(size_t bytes, uint32_t now);
    bool air_budget_ok(bool discovery, size_t est_bytes, uint32_t now);
    uint32_t rnd();

    TunnelLink& _link;
    Sha256Fn    _sha;
    Config      _cfg;

    bool        _online = false;
    std::string _own_key_hex;
    uint32_t    _pkt_id = 0;
    uint32_t    _rng;

    std::deque<OutFrag> _outq;
    uint32_t  _next_tx_ms = 0;
    TxState   _tx_state = TXS_IDLE;
    OutFrag   _cur;
    bool      _got_ack = false;
    uint32_t  _ack_deadline_ms = 0;
    uint8_t   _cur_attempt = 0;

    std::vector<Peer>  _peers;
    uint32_t           _peer_id_seq = 1;
    std::vector<Route> _routes;
    uint32_t           _route_seq = 0;

    std::map<std::string, Asm>      _assembly;   // key: sender + '\0' + pkt_id
    std::map<std::string, uint32_t> _seen;       // same key -> dedup expiry
    std::deque<std::vector<uint8_t>> _rx;

    uint32_t _bind_settle_ms = 0;
    uint32_t _bind_next_ms = 0;
    int      _bind_retries = 0;
    uint32_t _bind_pending_ms = 0;
    bool     _bind_pending = false;

    uint32_t _last_cleanup_ms = 0;
    uint32_t _air_bytes_window = 0, _air_bytes_total = 0, _air_window_start_ms = 0, _air_shed = 0;
    uint32_t _tx_packets = 0, _rx_packets = 0, _rx_dropped = 0;
    uint32_t _direct_tx = 0, _direct_fallbacks = 0, _bind_tx = 0, _bind_rx = 0;
};

} // namespace MeshCoreRNode

#endif // MESHCORE_RNODE_TUNNEL_ENGINE_H
