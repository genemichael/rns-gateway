/*
 * TunnelEngine.cpp - see TunnelEngine.h. Ported from the gateway's
 * MeshCoreInterface.cpp; comments there explain the history of each rule.
 *
 * SPDX-License-Identifier: MIT
 */
#include "TunnelEngine.h"

#include <cstring>

#include "SizePolicy.h"   // link_id_of_request: the one correct link id rule

namespace MeshCoreRNode {

using namespace MeshCoreTunnel;

namespace {

const uint32_t HOUR_MS = 3600000UL;
const size_t   MAX_PACKET = 508;        // RNode HW_MTU: nothing larger is a Reticulum packet
const size_t   MC_FRAMING_BYTES = 32;   // MeshCore packet overhead per text, as the gateway counts it

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool hex_to_key(const std::string& hex, uint8_t out[MC_PUBKEY_LEN]) {
    if (hex.size() != MC_PUBKEY_LEN * 2) return false;
    for (size_t i = 0; i < MC_PUBKEY_LEN; ++i) {
        int hi = hex_nibble(hex[i * 2]), lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

std::string key_to_hex(const uint8_t* k, size_t n) {
    static const char* h = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) { s += h[k[i] >> 4]; s += h[k[i] & 0xF]; }
    return s;
}

bool is_discovery_packet(const uint8_t* data, size_t len) {
    return is_broadcast_packet(data, len);   // ANNOUNCE or DATA+PLAIN
}

} // namespace

size_t TunnelEngine::fragment_text_len(uint16_t payload_size) {
    const size_t raw = HEADER_SIZE + payload_size;
    return 4 + (raw * 4 + 2) / 3;            // "RNS:" + unpadded base64url
}

bool TunnelEngine::fits_channel(uint16_t payload_size, size_t node_name_len) {
    // MeshCore sends "<name>: <text>" and silently truncates past MC_MAX_TEXT,
    // which would corrupt the fragment.
    return payload_size > 0 && node_name_len + 2 + fragment_text_len(payload_size) <= MC_MAX_TEXT;
}

TunnelEngine::TunnelEngine(TunnelLink& link, Sha256Fn sha256, const Config& cfg)
    : _link(link), _sha(sha256), _cfg(cfg), _rng(cfg.seed ? cfg.seed : 0x1234ABCD) {
    std::memset(_cur.target, 0, sizeof(_cur.target));
    _cur.mode = TX_CHANNEL;
    _cur.discovery = false;
}

uint32_t TunnelEngine::rnd() {          // xorshift32
    _rng ^= _rng << 13;
    _rng ^= _rng >> 17;
    _rng ^= _rng << 5;
    return _rng;
}

void TunnelEngine::start(uint32_t now) {
    const char* pk = _link.selfPubKeyHex();
    _own_key_hex = pk ? pk : "";
    // Start packet ids at a random point. Peers dedup on (sender, id) for
    // dedup_ttl_ms; restarting at 0 after a quick reboot would have them
    // discard our first packets as repeats.
    _pkt_id = rnd();
    _bind_settle_ms = now + BIND_SETTLE_MS;
    _bind_next_ms   = _bind_settle_ms;
    _bind_retries   = 0;
    _bind_pending   = false;
    _air_window_start_ms = now;
    _last_cleanup_ms = now;
    _next_tx_ms = now;
    _tx_state = TXS_IDLE;
    _online = true;
}

void TunnelEngine::stop() {
    _online = false;
    _outq.clear();
    _tx_state = TXS_IDLE;
}

uint32_t TunnelEngine::sender_ts(uint32_t now) const {
    uint32_t epoch = _link.nowEpoch();
    if (epoch != 0) return epoch;
    // Stand-in only: stamped on the wire, never treated as wall-clock truth.
    return 1700000000UL + (now / 1000UL);
}

void TunnelEngine::loop(uint32_t now) {
    if (!_online) return;
    if (_own_key_hex.empty()) {           // mesh identity can load after start()
        const char* pk = _link.selfPubKeyHex();
        if (pk && pk[0]) _own_key_hex = pk;
    }
    bind_step(now);
    process_outq(now);
    if ((uint32_t)(now - _last_cleanup_ms) >= 30000) {
        cleanup(now);
        _last_cleanup_ms = now;
    }
}

// ── outgoing worker ─────────────────────────────────────────────────────────

void TunnelEngine::process_outq(uint32_t now) {
    if (_tx_state == TXS_AWAIT_ACK) {
        if (_got_ack) {
            _direct_tx++;
            _tx_state = TXS_IDLE;
            _next_tx_ms = now + _cfg.direct_frag_delay_ms;
            return;
        }
        if ((int32_t)(now - _ack_deadline_ms) < 0) return;
        if (_cur_attempt < _cfg.direct_attempts) {
            _cur_attempt++;
            note_air(_cur.text.size() + MC_FRAMING_BYTES, now);
            if (_link.sendDirectText(_cur.target, _cur.text.c_str(), sender_ts(now))) {
                _ack_deadline_ms = now + _cfg.direct_ack_timeout_ms;
                return;
            }
        }
        direct_fallback(now);
        return;
    }

    if (_outq.empty()) return;
    if ((int32_t)(now - _next_tx_ms) < 0) return;

    _cur = _outq.front();
    _outq.pop_front();
    _got_ack = false;

    if (_cur.mode == TX_CHANNEL) {
        _link.sendChannelText(_cur.text.c_str(), sender_ts(now));
        note_air(_cur.text.size() + MC_FRAMING_BYTES, now);
        // Flood mode: wait out the repeater echo of this fragment before the
        // next one, or the two collide at the receiver.
        uint32_t gap = _cfg.fragment_delay_ms;
        uint32_t echo_gap = _link.channelFragAirtimeMs(_cur.text.size()) * _cfg.flood_gap_airtimes;
        if (echo_gap > gap) gap = echo_gap;
        _next_tx_ms = now + gap;
        return;
    }

    note_air(_cur.text.size() + MC_FRAMING_BYTES, now);
    _cur_attempt = 1;
    if (!_link.sendDirectText(_cur.target, _cur.text.c_str(), sender_ts(now))) {
        direct_fallback(now);
        return;
    }
    _ack_deadline_ms = now + _cfg.direct_ack_timeout_ms;
    _tx_state = TXS_AWAIT_ACK;
}

void TunnelEngine::direct_fallback(uint32_t now) {
    // Re-send this fragment on the channel; front so ordering is preserved.
    OutFrag f = _cur;
    f.mode = TX_CHANNEL;
    _outq.push_front(f);
    _direct_fallbacks++;
    _tx_state = TXS_IDLE;
    _next_tx_ms = now;
}

void TunnelEngine::on_direct_ack() {
    if (_tx_state == TXS_AWAIT_ACK) _got_ack = true;
}

// ── airtime budget ──────────────────────────────────────────────────────────

void TunnelEngine::note_air(size_t bytes, uint32_t now) {
    if ((uint32_t)(now - _air_window_start_ms) >= HOUR_MS) {
        _air_window_start_ms = now;
        _air_bytes_window = 0;
    }
    _air_bytes_window += (uint32_t)bytes;
    _air_bytes_total  += (uint32_t)bytes;
}

bool TunnelEngine::air_budget_ok(bool discovery, size_t est_bytes, uint32_t now) {
    if (_cfg.air_budget_bytes_h == 0) return true;
    if ((uint32_t)(now - _air_window_start_ms) >= HOUR_MS) {
        _air_window_start_ms = now;
        _air_bytes_window = 0;
    }
    uint32_t limit = discovery ? (_cfg.air_budget_bytes_h - _cfg.air_budget_bytes_h / 5)
                               : _cfg.air_budget_bytes_h;
    if (_air_bytes_window + (uint32_t)est_bytes > limit) { _air_shed++; return false; }
    return true;
}

// ── outbound ────────────────────────────────────────────────────────────────

TunnelEngine::SendResult TunnelEngine::send_packet(const uint8_t* data, size_t len, uint32_t now) {
    if (!_online) return SEND_OFFLINE;
    if (data == nullptr || len == 0) return SEND_EMPTY;

    const uint16_t ps = _cfg.payload_size;
    const uint8_t total = fragment_count(len, ps);
    if (total == 0) return SEND_TOO_LARGE;
    if (_outq.size() + total > _cfg.max_outq) return SEND_QUEUE_FULL;

    const bool discovery = is_discovery_packet(data, len);

    // Unicast to the MeshCore peer that owns this destination, if one is
    // bound. Announces and path requests always go on the channel.
    TxMode mode = TX_CHANNEL;
    uint8_t target[MC_PUBKEY_LEN];
    std::memset(target, 0, sizeof(target));
    if (!discovery && _cfg.allow_direct) {
        uint8_t tok[RNS_DST_LEN];
        const Route* r = nullptr;
        if (extract_rns_token(data, len, tok)) r = find_route(tok);
        // No route for the destination itself, but the app addressed the
        // packet to a transport node (two-address header): send it to the
        // MeshCore peer that transport node was last heard through.
        if (r == nullptr && (data[0] & 0x40) && len >= 2 + RNS_DST_LEN) r = find_route(data + 2);
        Peer* p = r ? peer_by_id(r->peer_id) : nullptr;
        if (p) { mode = TX_DIRECT; std::memcpy(target, p->key, MC_PUBKEY_LEN); }
    }

    const uint32_t id = _pkt_id++;
    std::vector<OutFrag> frags;
    frags.reserve(total);
    size_t est = 0;
    for (uint8_t idx = 0; idx < total; ++idx) {
        const size_t off = (size_t)idx * ps;
        const size_t chunk = (len - off < ps) ? (len - off) : ps;
        OutFrag f;
        f.mode = mode;
        std::memcpy(f.target, target, MC_PUBKEY_LEN);
        f.text = encode_channel_fragment(idx, id, total, data + off, chunk);
        f.discovery = false;
        if (f.text.empty()) return SEND_TOO_LARGE;
        est += f.text.size() + MC_FRAMING_BYTES;
        frags.push_back(f);
    }
    if (!air_budget_ok(discovery, est, now)) return SEND_AIR_BUDGET;

    for (auto& f : frags) _outq.push_back(f);
    _tx_packets++;
    return SEND_QUEUED;
}

// ── peers and routes ────────────────────────────────────────────────────────

TunnelEngine::Peer* TunnelEngine::peer_by_name(const std::string& name) {
    for (auto& p : _peers) if (p.name == name) return &p;
    return nullptr;
}
TunnelEngine::Peer* TunnelEngine::peer_by_key(const uint8_t* key) {
    for (auto& p : _peers) if (std::memcmp(p.key, key, MC_PUBKEY_LEN) == 0) return &p;
    return nullptr;
}
TunnelEngine::Peer* TunnelEngine::peer_by_id(uint32_t id) {
    for (auto& p : _peers) if (p.id == id) return &p;
    return nullptr;
}

void TunnelEngine::drop_peer(size_t idx) {
    const uint32_t id = _peers[idx].id;
    size_t keep = 0;
    for (size_t i = 0; i < _routes.size(); ++i)
        if (_routes[i].peer_id != id) _routes[keep++] = _routes[i];
    _routes.resize(keep);
    _peers.erase(_peers.begin() + (long)idx);
}

const TunnelEngine::Route* TunnelEngine::find_route(const uint8_t* token) const {
    for (const auto& r : _routes)
        if (std::memcmp(r.token, token, RNS_DST_LEN) == 0) return &r;
    return nullptr;
}

void TunnelEngine::set_route(const uint8_t* token, uint32_t peer_id) {
    for (auto& r : _routes) {
        if (std::memcmp(r.token, token, RNS_DST_LEN) != 0) continue;
        // A stale mapping is replaced the moment the real sender is seen.
        r.peer_id = peer_id;
        r.seq = _route_seq++;
        return;
    }
    if (_routes.size() >= MAX_ROUTES) {
        size_t oldest = 0;
        for (size_t i = 1; i < _routes.size(); ++i)
            if ((int32_t)(_routes[i].seq - _routes[oldest].seq) < 0) oldest = i;
        _routes.erase(_routes.begin() + (long)oldest);
    }
    Route r;
    std::memcpy(r.token, token, RNS_DST_LEN);
    r.peer_id = peer_id;
    r.seq = _route_seq++;
    _routes.push_back(r);
}

// ── discovery (RNSBIND / RNSBIND_REQ) ───────────────────────────────────────

void TunnelEngine::send_bind(bool is_req) {
    if (_own_key_hex.empty()) return;
    if (_outq.size() >= _cfg.max_outq) return;
    OutFrag f;
    f.mode = TX_CHANNEL;
    std::memset(f.target, 0, sizeof(f.target));
    f.text = encode_bind(_own_key_hex, _cfg.can_route, is_req);
    f.discovery = true;
    _outq.push_back(f);
    _bind_tx++;
}

void TunnelEngine::bind_step(uint32_t now) {
    if (_own_key_hex.empty()) return;
    if ((int32_t)(now - _bind_settle_ms) < 0) return;

    // Deferred answer to an overheard REQ.
    if (_bind_pending && (int32_t)(now - _bind_pending_ms) >= 0) {
        send_bind(false);
        _bind_pending = false;
    }
    if ((int32_t)(now - _bind_next_ms) < 0) return;

    if (_peers.empty() && _bind_retries < BIND_MAX_RETRIES) {
        send_bind(true);
        _bind_retries++;
        _bind_next_ms = now + BIND_RESP_WINDOW_MS;
    } else {
        _bind_retries = 0;
        send_bind(false);                  // quiet heartbeat
        _bind_next_ms = now + BIND_HEARTBEAT_MS;
    }
}

void TunnelEngine::handle_bind(const BindMsg& b, uint32_t now) {
    if (b.sender_name.empty() || b.mc_pubkey.empty()) return;   // nameless bind: dropped, as the reference does
    uint8_t key[MC_PUBKEY_LEN];
    if (!hex_to_key(b.mc_pubkey, key)) return;                  // cannot be a contact without the full key
    uint8_t own[MC_PUBKEY_LEN];
    if (hex_to_key(_own_key_hex, own) && std::memcmp(own, key, MC_PUBKEY_LEN) == 0) return;

    _bind_rx++;

    Peer* p = peer_by_name(b.sender_name);
    if (p == nullptr) {
        if (_peers.size() >= MAX_PEERS) {
            size_t oldest = 0;
            for (size_t i = 1; i < _peers.size(); ++i)
                if ((uint32_t)(now - _peers[i].last_seen_ms) > (uint32_t)(now - _peers[oldest].last_seen_ms))
                    oldest = i;
            drop_peer(oldest);
        }
        Peer n;
        n.name = b.sender_name;
        n.id = _peer_id_seq++;
        _peers.push_back(n);
        p = &_peers.back();
    }
    // A known name with a new key (board re-flashed): routes point at the
    // peer, not the key, so they follow without being touched.
    std::memcpy(p->key, key, MC_PUBKEY_LEN);
    p->can_route = b.can_route;
    p->last_seen_ms = now;

    if (b.is_req && !_own_key_hex.empty() && !_bind_pending) {
        _bind_pending = true;
        _bind_pending_ms = now + BIND_BACKOFF_MIN_MS + rnd() % (BIND_BACKOFF_MAX_MS - BIND_BACKOFF_MIN_MS);
    }

    // Contacts otherwise form only from adverts. Without this a peer can be
    // routable here yet unsendable in MeshCore.
    _link.ensureContact(key, b.sender_name.c_str());
}

// ── inbound ─────────────────────────────────────────────────────────────────

void TunnelEngine::on_channel_text(const char* text_c, uint32_t now) {
    if (!_online || text_c == nullptr) return;
    const std::string text(text_c);

    // Discovery messages take precedence when they appear before any "RNS:".
    const size_t rns_idx  = text.find(MSG_PREFIX);
    const size_t bind_idx = text.find(BIND_PREFIX);
    const size_t req_idx  = text.find(BIND_REQ_PREFIX);
    size_t eff_bind = std::string::npos;
    if (req_idx != std::string::npos && (bind_idx == std::string::npos || req_idx <= bind_idx))
        eff_bind = req_idx;
    else if (bind_idx != std::string::npos)
        eff_bind = bind_idx;

    if (eff_bind != std::string::npos && (rns_idx == std::string::npos || eff_bind < rns_idx)) {
        BindMsg b;
        if (parse_bind(text, b)) handle_bind(b, now);
        return;
    }
    if (rns_idx == std::string::npos) return;

    std::string sender;
    if (rns_idx > 0) {
        sender = text.substr(0, rns_idx);
        while (!sender.empty() && (sender.back() == ' ' || sender.back() == ':')) sender.pop_back();
    }
    process_fragment(text.substr(rns_idx), sender, nullptr, now);
}

void TunnelEngine::on_contact_text(const uint8_t* pub_key, const char* text_c, uint32_t now) {
    if (!_online || pub_key == nullptr || text_c == nullptr) return;
    const std::string text(text_c);
    if (text.rfind(MSG_PREFIX, 0) != 0) return;          // not a tunnel fragment

    // A direct message is peer-encrypted: this key IS the sender. Use the
    // peer's name as the assembly key so fragments of one packet that arrive
    // partly direct and partly by channel fallback still join.
    const Peer* p = peer_by_key(pub_key);
    const std::string sender = p ? p->name : key_to_hex(pub_key, 6);
    process_fragment(text, sender, p, now);
}

void TunnelEngine::process_fragment(const std::string& text, const std::string& sender,
                                    const Peer* direct_from, uint32_t now) {
    FragHeader hdr;
    std::vector<uint8_t> chunk;
    if (!decode_channel_fragment(text, hdr, chunk)) return;

    std::string key = sender;
    key.push_back('\0');
    key.append(reinterpret_cast<const char*>(&hdr.pkt_id), sizeof(hdr.pkt_id));

    auto seen = _seen.find(key);
    if (seen != _seen.end()) {
        if ((int32_t)(now - seen->second) < 0) return;   // already delivered
        _seen.erase(seen);
    }

    auto ait = _assembly.find(key);
    if (ait == _assembly.end()) {
        if (_assembly.size() >= _cfg.max_assembly) { _rx_dropped++; return; }
        Asm fresh;
        fresh.total = hdr.frag_total;
        fresh.ts = now;
        ait = _assembly.insert(std::make_pair(key, fresh)).first;
    }
    Asm& a = ait->second;
    if (a.total != hdr.frag_total) return;               // not the same packet
    a.ts = now;
    if (a.frags.count(hdr.frag_idx)) return;
    a.frags[hdr.frag_idx] = chunk;

    if (a.frags.size() < a.total) {
        // Cross-copy completion: a re-sent packet arrives under a new id.
        // Merge only when the copies provably carry the same packet: same
        // sender, same fragment count, and every shared index byte-identical.
        const size_t sender_prefix = sender.size() + 1;
        std::string donor;
        for (auto it = _assembly.begin(); it != _assembly.end(); ++it) {
            if (it->first == key) continue;
            if (it->first.compare(0, sender_prefix, key, 0, sender_prefix) != 0) continue;
            Asm& other = it->second;
            if (other.total != a.total) continue;
            bool overlap = false, same = true;
            for (const auto& f : a.frags) {
                auto o = other.frags.find(f.first);
                if (o == other.frags.end()) continue;
                overlap = true;
                if (o->second != f.second) { same = false; break; }
            }
            if (!overlap || !same) continue;
            for (const auto& f : other.frags)
                if (!a.frags.count(f.first)) a.frags[f.first] = f.second;
            donor = it->first;
            break;
        }
        // The older copy has given everything it had. Drop it now rather than
        // let it hold a table slot until the fragment timeout.
        if (!donor.empty()) _assembly.erase(donor);
        if (a.frags.size() < a.total) return;
    }

    std::vector<uint8_t> full;
    bool ok = true;
    for (unsigned i = 0; i < a.total && ok; ++i) {
        auto it = a.frags.find((uint8_t)i);
        if (it == a.frags.end()) { ok = false; break; }
        full.insert(full.end(), it->second.begin(), it->second.end());
        if (full.size() > MAX_PACKET) ok = false;
    }
    _assembly.erase(key);
    if (!ok || full.empty()) { _rx_dropped++; return; }

    if (_seen.size() >= MAX_SEEN) _seen.erase(_seen.begin());
    _seen[key] = now + _cfg.dedup_ttl_ms;

    learn(full, sender, direct_from);

    if (_rx.size() >= _cfg.max_rx) { _rx_dropped++; return; }
    _rx.push_back(full);
    _rx_packets++;
}

bool TunnelEngine::pop_received(std::vector<uint8_t>& out) {
    if (_rx.empty()) return false;
    out = _rx.front();
    _rx.pop_front();
    return true;
}

// Bind what this packet tells us about where its sender can be reached.
void TunnelEngine::learn(const std::vector<uint8_t>& full, const std::string& sender,
                         const Peer* direct_from) {
    // For a DIRECT rx the peer is the key the fragment was decrypted from.
    // Only a CHANNEL rx has to go through the name table.
    const Peer* p = direct_from ? direct_from : peer_by_name(sender);
    if (p == nullptr) return;
    const uint32_t pid = p->id;

    // The packet's address: for an announce, the announced destination; for
    // a proof, the link or packet it answers. Either way, replies go to pid.
    uint8_t tok[RNS_DST_LEN];
    if (extract_rns_token(full.data(), full.size(), tok)) set_route(tok, pid);

    // A two-address header names the Reticulum transport node that relayed
    // the packet (a gateway). Remember which MeshCore peer that is: the app
    // addresses packets for far destinations to that transport node, often
    // from a path it cached long before this device booted, so no announce
    // for the destination itself may ever cross the tunnel again.
    if ((full[0] & 0x40) && full.size() >= 2 + RNS_DST_LEN) set_route(full.data() + 2, pid);

    const uint8_t ptype = full[0] & 0x03;
    const uint8_t dtype = (full[0] >> 2) & 0x03;

    // DATA from a peer: pre-bind the packet hash so the delivery proof the
    // app sends back (addressed to that hash) can go unicast.
    if (ptype == RNS_PTYPE_DATA && dtype != RNS_DTYPE_PLAIN) {
        std::vector<uint8_t> pre;
        if (packet_hash_preimage(full.data(), full.size(), pre)) {
            uint8_t dig[32];
            _sha(pre.data(), pre.size(), dig);
            if (find_route(dig) == nullptr) set_route(dig, pid);
        }
    }

    // LINKREQUEST from a peer: pre-bind the link id so the app's link proof
    // and link data can go unicast.
    uint8_t link_id[RNS_DST_LEN];
    if (SizePolicy::link_id_of_request(full.data(), full.size(), _sha, link_id))
        set_route(link_id, pid);
}

// ── housekeeping ────────────────────────────────────────────────────────────

void TunnelEngine::cleanup(uint32_t now) {
    for (auto it = _assembly.begin(); it != _assembly.end();) {
        if ((uint32_t)(now - it->second.ts) > _cfg.fragment_timeout_ms) it = _assembly.erase(it);
        else ++it;
    }
    for (auto it = _seen.begin(); it != _seen.end();) {
        if ((int32_t)(now - it->second) >= 0) it = _seen.erase(it);
        else ++it;
    }
    for (size_t i = 0; i < _peers.size();) {
        if ((uint32_t)(now - _peers[i].last_seen_ms) > _cfg.peer_ttl_ms) drop_peer(i);
        else ++i;
    }
}

} // namespace MeshCoreRNode
