/*
 * Host tests for TunnelEngine, the Reticulum-free port of the gateway tunnel.
 * Run: ./scripts/run_rnode_host_tests.sh
 *
 * A FakeLink stands in for MeshCore. Fragments it "transmits" are checked
 * with the gateway's own codec, which is what a gateway would decode them with.
 */
#include "TunnelEngine.h"
#include "SizePolicy.h"
#include "sha256_host.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace MeshCoreRNode;
using namespace MeshCoreTunnel;

static int g_fail = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__);\
            ++g_fail;                                                           \
        }                                                                       \
    } while (0)

typedef std::vector<uint8_t> Bytes;

static std::string hexkey(uint8_t seed) {
    static const char* h = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 32; ++i) { uint8_t b = (uint8_t)(seed + i); s += h[b >> 4]; s += h[b & 15]; }
    return s;
}
static Bytes rawkey(uint8_t seed) {
    Bytes k(32);
    for (int i = 0; i < 32; ++i) k[i] = (uint8_t)(seed + i);
    return k;
}

struct Sent {
    bool        direct;
    Bytes       key;
    std::string text;
    uint32_t    at_ms;
};

struct FakeLink : public TunnelLink {
    std::string own_key;
    uint32_t    epoch = 0;
    uint32_t    airtime_ms = 0;          // 0 = zero-hop mode
    bool        direct_ok = true;
    uint32_t    now_ms = 0;              // set by the test driver
    std::vector<Sent> sent;
    std::vector<std::pair<Bytes, std::string>> contacts;

    bool sendChannelText(const char* text, uint32_t) override {
        sent.push_back(Sent{false, Bytes(), text, now_ms});
        return true;
    }
    bool sendDirectText(const uint8_t* pk, const char* text, uint32_t) override {
        if (!direct_ok) return false;
        sent.push_back(Sent{true, Bytes(pk, pk + 32), text, now_ms});
        return true;
    }
    bool ensureContact(const uint8_t* pk, const char* name) override {
        contacts.push_back(std::make_pair(Bytes(pk, pk + 32), std::string(name)));
        return true;
    }
    const char* selfPubKeyHex() override { return own_key.c_str(); }
    uint32_t nowEpoch() override { return epoch; }
    uint32_t channelFragAirtimeMs(size_t) override { return airtime_ms; }
};

static TunnelEngine::Config quiet_cfg() {
    TunnelEngine::Config c;
    c.air_budget_bytes_h = 0;
    return c;
}

// Run the engine's loop from 'from' to 'to' in 50 ms steps.
static void run(TunnelEngine& e, FakeLink& l, uint32_t from, uint32_t to) {
    for (uint32_t t = from; t <= to; t += 50) { l.now_ms = t; e.loop(t); }
}

// Reticulum-shaped packet of exactly total_len bytes.
static Bytes pkt(uint8_t ptype, uint8_t dtype, uint8_t dest_seed, uint8_t context, size_t total_len) {
    Bytes p;
    p.push_back((uint8_t)((ptype & 3) | ((dtype & 3) << 2)));
    p.push_back(0);
    for (int i = 0; i < 16; ++i) p.push_back((uint8_t)(dest_seed + i));
    p.push_back(context);
    while (p.size() < total_len) p.push_back((uint8_t)(p.size() * 7 + dest_seed));
    return p;
}

// Decode a list of fragment texts with the gateway codec and rebuild the packet.
static bool rebuild(const std::vector<std::string>& texts, Bytes& out, uint32_t* id = nullptr) {
    out.clear();
    for (size_t i = 0; i < texts.size(); ++i) {
        FragHeader h;
        Bytes chunk;
        if (!decode_channel_fragment(texts[i], h, chunk)) return false;
        if (h.frag_idx != i || h.frag_total != texts.size()) return false;
        if (id) *id = h.pkt_id;
        out.insert(out.end(), chunk.begin(), chunk.end());
    }
    return true;
}

static std::vector<std::string> channel_texts(const FakeLink& l) {
    std::vector<std::string> v;
    for (const auto& s : l.sent) if (!s.direct) v.push_back(s.text);
    return v;
}

static void test_text_size() {
    CHECK(TunnelEngine::fragment_text_len(96) == 140, "96 byte payload is 140 chars of text");
    CHECK(TunnelEngine::fragment_text_len(64) == 98, "64 byte payload is 98 chars, as the gateway sends");
    CHECK(TunnelEngine::fits_channel(96, 18), "payload 96 fits behind an 18 char name");
    CHECK(!TunnelEngine::fits_channel(96, 19), "payload 96 does not fit behind a 19 char name");
    CHECK(TunnelEngine::fits_channel(64, 60), "payload 64 fits behind a 60 char name");
}

static void test_fragments_and_pacing() {
    FakeLink l;                                   // no key: no discovery chatter
    TunnelEngine e(l, sha256_host::sha256, quiet_cfg());
    e.start(0);
    Bytes p = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, 0x10, 0, 300);
    CHECK(e.send_packet(p.data(), p.size(), 0) == TunnelEngine::SEND_QUEUED, "packet queued");
    CHECK(e.outq_depth() == 4, "300 bytes at payload 96 is 4 fragments");
    run(e, l, 0, 10000);

    CHECK(l.sent.size() == 4, "4 fragments transmitted");
    Bytes back;
    CHECK(rebuild(channel_texts(l), back) && back == p, "gateway codec rebuilds the packet");
    for (const auto& s : l.sent) CHECK(s.text.size() <= 140, "fragment text within 140 chars");
    CHECK(l.sent[1].at_ms - l.sent[0].at_ms == 2500 && l.sent[3].at_ms - l.sent[2].at_ms == 2500,
          "zero-hop: 2.5 s between channel fragments");

    // Flood mode: 12 airtimes between fragments.
    FakeLink f;
    f.airtime_ms = 500;
    TunnelEngine ef(f, sha256_host::sha256, quiet_cfg());
    ef.start(0);
    ef.send_packet(p.data(), p.size(), 0);
    run(ef, f, 0, 30000);
    CHECK(f.sent.size() == 4 && f.sent[1].at_ms - f.sent[0].at_ms == 6000,
          "flood: 12 fragment airtimes between channel fragments");
}

static void test_packet_ids() {
    FakeLink l;
    TunnelEngine::Config c = quiet_cfg();
    c.seed = 0xCAFE1234;
    TunnelEngine e(l, sha256_host::sha256, c);
    e.start(0);
    Bytes p = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, 0x10, 0, 50);
    e.send_packet(p.data(), p.size(), 0);
    e.send_packet(p.data(), p.size(), 0);
    run(e, l, 0, 6000);
    FragHeader h0, h1;
    Bytes tmp;
    CHECK(l.sent.size() == 2 && decode_channel_fragment(l.sent[0].text, h0, tmp) &&
          decode_channel_fragment(l.sent[1].text, h1, tmp), "two single-fragment packets");
    CHECK(h1.pkt_id == h0.pkt_id + 1, "packet ids count up");
    CHECK(h0.pkt_id != 0, "packet ids do not restart at zero after a reboot");
}

// Deliver everything A has transmitted on the channel to B, as MeshCore would:
// "<name>: <text>". 'drop' lists indexes (into A's new texts) to lose.
static size_t deliver(FakeLink& from, size_t from_idx, const char* name, TunnelEngine& to,
                      uint32_t now, const std::vector<size_t>& drop = std::vector<size_t>()) {
    size_t n = 0;
    for (size_t i = from_idx; i < from.sent.size(); ++i, ++n) {
        if (from.sent[i].direct) continue;
        bool lost = false;
        for (size_t d : drop) if (d == n) lost = true;
        if (lost) continue;
        std::string wire = std::string(name) + ": " + from.sent[i].text;
        to.on_channel_text(wire.c_str(), now);
    }
    return from.sent.size();
}

static void test_reassembly_and_dedup() {
    FakeLink la, lb;
    TunnelEngine a(la, sha256_host::sha256, quiet_cfg()), b(lb, sha256_host::sha256, quiet_cfg());
    a.start(0); b.start(0);
    Bytes p = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0x20, 0, 500);
    a.send_packet(p.data(), p.size(), 0);
    run(a, la, 0, 20000);
    CHECK(la.sent.size() == 6, "500 bytes is 6 fragments");

    deliver(la, 0, "NodeA", b, 20000);
    Bytes got;
    CHECK(b.pop_received(got) && got == p, "peer reassembles the packet");
    CHECK(!b.pop_received(got), "exactly one packet");

    deliver(la, 0, "NodeA", b, 21000);            // repeater echo of every fragment
    CHECK(!b.pop_received(got), "repeated fragments are not delivered twice");
    CHECK(b.assembly_count() == 0, "repeats leave no partial packet behind");

    // Out of order arrival.
    FakeLink lc;
    TunnelEngine c(lc, sha256_host::sha256, quiet_cfg());
    c.start(0);
    for (size_t i = la.sent.size(); i-- > 0;)
        c.on_channel_text(("NodeA: " + la.sent[i].text).c_str(), 100);
    CHECK(c.pop_received(got) && got == p, "fragments in reverse order still reassemble");
}

static void test_two_lossy_copies_complete() {
    FakeLink la, lb;
    TunnelEngine a(la, sha256_host::sha256, quiet_cfg()), b(lb, sha256_host::sha256, quiet_cfg());
    a.start(0); b.start(0);
    Bytes p = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, 0x30, 0, 300);   // 4 fragments
    a.send_packet(p.data(), p.size(), 0);
    run(a, la, 0, 12000);
    size_t mark = deliver(la, 0, "NodeA", b, 12000, {1});                // copy 1 loses fragment 1
    Bytes got;
    CHECK(!b.pop_received(got), "incomplete copy is held");

    a.send_packet(p.data(), p.size(), 13000);                            // same bytes, new packet id
    run(a, la, 13000, 25000);
    deliver(la, mark, "NodeA", b, 25000, {2});                           // copy 2 loses fragment 2
    CHECK(b.pop_received(got) && got == p, "two lossy copies complete one packet");
    CHECK(!b.pop_received(got) && b.assembly_count() == 0, "and only one, with nothing left over");

    // Different packets from the same sender must never merge.
    Bytes q = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, 0x31, 0, 300);
    FakeLink lc, ld;
    TunnelEngine c(lc, sha256_host::sha256, quiet_cfg()), d(ld, sha256_host::sha256, quiet_cfg());
    c.start(0); d.start(0);
    c.send_packet(p.data(), p.size(), 0);
    run(c, lc, 0, 12000);
    mark = deliver(lc, 0, "NodeC", d, 12000, {1});
    c.send_packet(q.data(), q.size(), 13000);
    run(c, lc, 13000, 25000);
    deliver(lc, mark, "NodeC", d, 25000, {2});
    CHECK(!d.pop_received(got), "copies of different packets do not merge");
}

static void test_reassembly_limits() {
    FakeLink l;
    TunnelEngine::Config cfg = quiet_cfg();
    TunnelEngine e(l, sha256_host::sha256, cfg);
    e.start(0);
    Bytes got;

    // More partial packets than the table holds: the extra ones are refused.
    for (uint32_t id = 0; id < 12; ++id) {
        uint8_t b = (uint8_t)id;
        std::string t = "Peer: " + encode_channel_fragment(0, 1000 + id, 2, &b, 1);
        e.on_channel_text(t.c_str(), 0);
    }
    CHECK(e.assembly_count() == cfg.max_assembly, "partial packet table is capped");

    // A partial packet is dropped after the fragment timeout.
    run(e, l, 0, 301000 + 30000);
    CHECK(e.assembly_count() == 0, "partial packets time out");

    // Fragments that disagree on the total are not the same packet.
    uint8_t x = 1;
    e.on_channel_text(("Peer: " + encode_channel_fragment(0, 7, 2, &x, 1)).c_str(), 400000);
    e.on_channel_text(("Peer: " + encode_channel_fragment(1, 7, 3, &x, 1)).c_str(), 400000);
    CHECK(!e.pop_received(got), "mismatched fragment totals do not complete a packet");

    // Nothing larger than a Reticulum packet is handed on.
    Bytes big(120, 0x55);
    for (uint8_t i = 0; i < 5; ++i)   // 5 x 120 = 600 bytes
        e.on_channel_text(("Big: " + encode_channel_fragment(i, 9, 5, big.data(), big.size())).c_str(), 400000);
    CHECK(!e.pop_received(got) && e.rx_dropped() > 0, "oversize reassembly is dropped");

    // Garbage is ignored.
    e.on_channel_text("Peer: hello there", 400000);
    e.on_channel_text("Peer: RNS:!!!!", 400000);
    e.on_channel_text("RNS:", 400000);
    CHECK(!e.pop_received(got), "non-tunnel and malformed texts are ignored");
}

static void test_discovery() {
    FakeLink la, lb;
    la.own_key = hexkey(0x01);
    lb.own_key = hexkey(0x81);
    TunnelEngine a(la, sha256_host::sha256, quiet_cfg()), b(lb, sha256_host::sha256, quiet_cfg());
    a.start(0);
    b.start(0);

    run(a, la, 0, 4900);
    CHECK(la.sent.empty(), "no discovery before the settle time");
    run(a, la, 4950, 5200);
    CHECK(la.sent.size() == 1 && la.sent[0].text == "RNSBIND_REQ:" + hexkey(0x01) + ":E",
          "with no peers, asks for binds and advertises itself as an edge");

    // B hears the request, learns A, and answers after a random 3-15 s.
    run(b, lb, 0, 5200);                          // B has sent its own request by now
    deliver(la, 0, "NodeA", b, 5200);
    CHECK(b.peer_count() == 1, "request teaches the hearer about the sender");
    CHECK(lb.contacts.size() == 1 && lb.contacts[0].first == rawkey(0x01) &&
          lb.contacts[0].second == "NodeA", "MeshCore contact ensured for the peer");
    run(b, lb, 5250, 8100);
    size_t binds = 0;
    for (const auto& s : lb.sent) if (s.text == "RNSBIND:" + hexkey(0x81) + ":E") binds++;
    CHECK(binds == 0, "answer is not sent before 3 s");
    run(b, lb, 8150, 20300);
    binds = 0;
    for (const auto& s : lb.sent) if (s.text == "RNSBIND:" + hexkey(0x81) + ":E") binds++;
    CHECK(binds >= 1, "answer is sent within 15 s");

    deliver(lb, 0, "NodeB", a, 20300);
    CHECK(a.peer_count() == 1 && a.bind_rx() >= 1, "requester learns the peer from the answer");

    // Things that must not become peers.
    FakeLink lc;
    lc.own_key = hexkey(0x41);
    TunnelEngine c(lc, sha256_host::sha256, quiet_cfg());
    c.start(0);
    c.on_channel_text(("Echo: RNSBIND:" + hexkey(0x41) + ":R").c_str(), 100);      // our own key
    c.on_channel_text(("RNSBIND:" + hexkey(0x55) + ":R").c_str(), 100);            // no sender name
    c.on_channel_text("Short: RNSBIND:abcdef:R", 100);                             // not a full key
    CHECK(c.peer_count() == 0, "own key, nameless and short-key binds are ignored");
    c.on_channel_text(("Gw1: RNSBIND:" + hexkey(0x55) + ":R").c_str(), 100);
    CHECK(c.peer_count() == 1, "a gateway's router bind is accepted");
}

// A and B know each other; returns after the discovery traffic has drained.
struct Pair {
    FakeLink la, lb;
    TunnelEngine a, b;
    Pair() : a(la, sha256_host::sha256, quiet_cfg()), b(lb, sha256_host::sha256, quiet_cfg()) {
        la.own_key = hexkey(0x01);
        lb.own_key = hexkey(0x81);
        a.start(0); b.start(0);
        a.on_channel_text(("NodeB: RNSBIND:" + hexkey(0x81) + ":R").c_str(), 0);
        b.on_channel_text(("NodeA: RNSBIND:" + hexkey(0x01) + ":E").c_str(), 0);
        run(a, la, 0, 12000);       // lets the boot heartbeat bind go out
        run(b, lb, 0, 12000);
        la.sent.clear(); lb.sent.clear();
    }
};

static void test_direct_routing_with_ack() {
    Pair t;
    // B announces a destination on the channel; A learns that it lives at B.
    Bytes ann = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, 0x50, 0, 180);
    t.b.send_packet(ann.data(), ann.size(), 12000);
    run(t.b, t.lb, 12000, 20000);
    deliver(t.lb, 0, "NodeB", t.a, 20000);
    Bytes got;
    CHECK(t.a.pop_received(got) && got == ann && t.a.route_count() == 1, "announce learned as a route");

    // A message to that destination goes unicast to B, fragment by fragment, each acknowledged.
    Bytes msg = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0x50, 0, 250);     // 3 fragments
    t.a.send_packet(msg.data(), msg.size(), 20000);
    run(t.a, t.la, 20000, 20050);
    CHECK(t.la.sent.size() == 1 && t.la.sent[0].direct && t.la.sent[0].key == rawkey(0x81),
          "first fragment sent unicast to the peer's MeshCore key");
    run(t.a, t.la, 20100, 23000);
    CHECK(t.la.sent.size() == 1, "next fragment waits for the ACK");
    t.a.on_direct_ack();
    run(t.a, t.la, 23050, 23700);
    CHECK(t.la.sent.size() == 2 && t.la.sent[1].direct, "second fragment follows the ACK after 0.5 s");
    t.a.on_direct_ack();
    run(t.a, t.la, 23750, 24400);
    t.a.on_direct_ack();
    run(t.a, t.la, 24450, 25000);
    CHECK(t.la.sent.size() == 3 && t.a.direct_tx() == 3 && t.a.direct_fallbacks() == 0,
          "all three fragments delivered unicast");

    // B receives them as direct messages and reassembles.
    for (const auto& s : t.la.sent) t.b.on_contact_text(rawkey(0x01).data(), s.text.c_str(), 25000);
    CHECK(t.b.pop_received(got) && got == msg, "unicast fragments reassemble at the peer");

    // Announces and path requests never go unicast.
    t.la.sent.clear();
    Bytes ann2 = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, 0x50, 0, 90);
    t.a.send_packet(ann2.data(), ann2.size(), 26000);
    run(t.a, t.la, 26000, 27000);
    CHECK(t.la.sent.size() == 1 && !t.la.sent[0].direct, "announce stays on the channel");
}

static void test_direct_retry_and_fallback() {
    Pair t;
    Bytes ann = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, 0x50, 0, 90);
    t.a.on_channel_text(("NodeB: " + encode_channel_fragment(0, 1, 1, ann.data(), ann.size())).c_str(), 12000);
    Bytes got;
    t.a.pop_received(got);

    Bytes msg = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0x50, 0, 60);      // 1 fragment
    t.a.send_packet(msg.data(), msg.size(), 12000);
    run(t.a, t.la, 12000, 15900);
    CHECK(t.la.sent.size() == 1 && t.la.sent[0].direct, "first unicast attempt");
    run(t.a, t.la, 15950, 19900);
    CHECK(t.la.sent.size() == 2 && t.la.sent[1].direct, "second unicast attempt after 4 s without ACK");
    run(t.a, t.la, 19950, 21000);
    CHECK(t.la.sent.size() == 3 && !t.la.sent[2].direct && t.la.sent[2].text == t.la.sent[0].text,
          "then the same fragment goes on the channel");
    CHECK(t.a.direct_fallbacks() == 1, "fallback counted");

    // MeshCore refusing the unicast (no contact) falls back at once.
    t.la.sent.clear();
    t.la.direct_ok = false;
    t.a.send_packet(msg.data(), msg.size(), 30000);
    run(t.a, t.la, 30000, 30100);
    CHECK(t.la.sent.size() == 1 && !t.la.sent[0].direct, "refused unicast falls back immediately");
}

static void test_reply_routes_are_prebound() {
    // A peer opens a link to the app. The app's link proof is addressed to the
    // link id, which must already point at that peer.
    Pair t;
    Bytes lr{0x02, 0x00};
    for (int i = 0; i < 16; ++i) lr.push_back((uint8_t)(0x10 + i));
    lr.push_back(0x00);
    for (int i = 0; i < 64; ++i) lr.push_back((uint8_t)(i * 3 + 1));
    lr.push_back(0x20); lr.push_back(0x01); lr.push_back(0xF4);          // link MTU bytes
    // Link id of this exact request, from Reticulum 1.6.2.
    const uint8_t link_id[16] = {0xc4, 0x57, 0x4e, 0xd8, 0x0e, 0xda, 0xa5, 0x28,
                                 0xe6, 0x34, 0xcc, 0x41, 0x93, 0x35, 0xe1, 0x14};
    t.a.on_channel_text(("NodeB: " + encode_channel_fragment(0, 5, 1, lr.data(), lr.size())).c_str(), 12000);
    Bytes got;
    CHECK(t.a.pop_received(got) && got == lr, "link request delivered");

    Bytes proof{(uint8_t)(RNS_PTYPE_PROOF | (RNS_DTYPE_LINK << 2)), 0x00};
    proof.insert(proof.end(), link_id, link_id + 16);
    proof.push_back(0xFF);
    proof.resize(60, 0x77);
    t.a.send_packet(proof.data(), proof.size(), 12000);
    run(t.a, t.la, 12000, 12100);
    CHECK(t.la.sent.size() == 1 && t.la.sent[0].direct && t.la.sent[0].key == rawkey(0x81),
          "link proof goes unicast to the peer that asked");

    // Opportunistic DATA from a peer: the delivery proof is addressed to the
    // packet hash, which must point at that peer too.
    Pair u;
    Bytes data = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0x60, 0, 80);
    u.a.on_channel_text(("NodeB: " + encode_channel_fragment(0, 6, 1, data.data(), data.size())).c_str(), 12000);
    u.a.pop_received(got);
    Bytes pre;
    packet_hash_preimage(data.data(), data.size(), pre);
    uint8_t dig[32];
    sha256_host::sha256(pre.data(), pre.size(), dig);
    Bytes dproof{(uint8_t)RNS_PTYPE_PROOF, 0x00};
    dproof.insert(dproof.end(), dig, dig + 16);
    dproof.push_back(0x00);
    dproof.resize(83, 0x66);
    u.a.send_packet(dproof.data(), dproof.size(), 12000);
    run(u.a, u.la, 12000, 12100);
    CHECK(u.la.sent.size() == 1 && u.la.sent[0].direct, "delivery proof goes unicast to the sender");
}

// Two-address packet: [flags|0x40][hops][transport id:16][dest:16][context][payload]
static Bytes pkt2(uint8_t ptype, uint8_t dtype, uint8_t transport_seed, uint8_t dest_seed, size_t total_len) {
    Bytes p;
    p.push_back((uint8_t)(0x40 | 0x10 | (ptype & 3) | ((dtype & 3) << 2)));
    p.push_back(1);
    for (int i = 0; i < 16; ++i) p.push_back((uint8_t)(transport_seed + i));
    for (int i = 0; i < 16; ++i) p.push_back((uint8_t)(dest_seed + i));
    p.push_back(0);
    while (p.size() < total_len) p.push_back((uint8_t)(p.size() * 5 + dest_seed));
    return p;
}

static void test_route_by_transport_node() {
    // A gateway relays an announce for one destination. The app later sends
    // to a DIFFERENT destination through that same gateway, from a path it
    // had cached. No announce for it has crossed the tunnel, but the packet
    // names the gateway's transport id, and that is enough to go unicast.
    Pair t;
    Bytes ann = pkt2(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, 0xC0, 0x30, 180);
    for (size_t off = 0, i = 0; off < ann.size(); off += 96, ++i) {
        size_t n = (ann.size() - off < 96) ? ann.size() - off : 96;
        t.a.on_channel_text(("NodeB: " + encode_channel_fragment((uint8_t)i, 900, 2, ann.data() + off, n)).c_str(), 12000);
    }
    Bytes got;
    CHECK(t.a.pop_received(got) && got == ann, "relayed announce delivered");
    CHECK(t.a.route_count() == 2, "both the destination and the transport node are learned");

    Bytes far = pkt2(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0xC0, 0x90, 200);      // unknown destination, known transport
    t.a.send_packet(far.data(), far.size(), 12000);
    run(t.a, t.la, 12000, 12100);
    CHECK(t.la.sent.size() == 1 && t.la.sent[0].direct && t.la.sent[0].key == rawkey(0x81),
          "packet for an unknown destination goes unicast to its transport node's peer");

    // Unknown destination and no transport node named: still the channel.
    Pair u;
    Bytes plain = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0x90, 0, 60);
    u.a.send_packet(plain.data(), plain.size(), 12000);
    run(u.a, u.la, 12000, 12100);
    CHECK(u.la.sent.size() == 1 && !u.la.sent[0].direct, "no route and no transport node: channel");

    // Unknown transport node: channel too.
    Bytes other = pkt2(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0xD0, 0x90, 60);
    Pair v;
    v.a.send_packet(other.data(), other.size(), 12000);
    run(v.a, v.la, 12000, 12100);
    CHECK(v.la.sent.size() == 1 && !v.la.sent[0].direct, "unknown transport node: channel");
}

static void test_mixed_direct_and_channel_join() {
    // A peer's packet arrives partly unicast and partly by channel fallback.
    Pair t;
    Bytes p = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0x70, 0, 200);       // 3 fragments at 96
    std::vector<std::string> f;
    for (uint8_t i = 0; i < 3; ++i) {
        size_t off = i * 96, n = (p.size() - off < 96) ? p.size() - off : 96;
        f.push_back(encode_channel_fragment(i, 77, 3, p.data() + off, n));
    }
    t.a.on_contact_text(rawkey(0x81).data(), f[0].c_str(), 12000);
    t.a.on_channel_text(("NodeB: " + f[1]).c_str(), 12000);
    t.a.on_contact_text(rawkey(0x81).data(), f[2].c_str(), 12000);
    Bytes got;
    CHECK(t.a.pop_received(got) && got == p, "unicast and channel fragments of one packet join");
}

static void test_send_limits() {
    FakeLink l;
    TunnelEngine::Config cfg = quiet_cfg();
    TunnelEngine e(l, sha256_host::sha256, cfg);
    Bytes p = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0x20, 0, 500);       // 6 fragments
    CHECK(e.send_packet(p.data(), p.size(), 0) == TunnelEngine::SEND_OFFLINE, "refused before start");
    e.start(0);
    CHECK(e.send_packet(p.data(), 0, 0) == TunnelEngine::SEND_EMPTY, "empty packet refused");
    for (int i = 0; i < 10; ++i)
        CHECK(e.send_packet(p.data(), p.size(), 0) == TunnelEngine::SEND_QUEUED, "queue has room");
    CHECK(e.send_packet(p.data(), p.size(), 0) == TunnelEngine::SEND_QUEUE_FULL,
          "queue of 64 fragments refuses an 11th 6-fragment packet");
    CHECK(e.outq_depth() == 60, "a refused packet queues nothing");
    Bytes huge(255 * 96 + 1, 0);
    CHECK(e.send_packet(huge.data(), huge.size(), 0) == TunnelEngine::SEND_TOO_LARGE,
          "more than 255 fragments refused");
}

static void test_air_budget() {
    FakeLink l;
    TunnelEngine::Config cfg;
    cfg.air_budget_bytes_h = 1000;
    TunnelEngine e(l, sha256_host::sha256, cfg);
    e.start(0);
    Bytes data = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, 0x20, 0, 96);     // 1 fragment, 140 + 32 bytes
    Bytes ann  = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, 0x20, 0, 96);
    uint32_t now = 0;
    for (int i = 0; i < 4; ++i) {
        CHECK(e.send_packet(data.data(), data.size(), now) == TunnelEngine::SEND_QUEUED, "inside the budget");
        run(e, l, now, now + 2500);
        now += 2600;
    }
    CHECK(e.air_bytes_hour() == 4 * 172, "air bytes counted with framing");
    // 688 used. An announce may only fill to 80% (800); data may fill to 100%.
    CHECK(e.send_packet(ann.data(), ann.size(), now) == TunnelEngine::SEND_AIR_BUDGET,
          "announce shed above 80% of the budget");
    CHECK(e.send_packet(data.data(), data.size(), now) == TunnelEngine::SEND_QUEUED, "data still passes");
    run(e, l, now, now + 2500);
    now += 2600;
    CHECK(e.send_packet(data.data(), data.size(), now) == TunnelEngine::SEND_AIR_BUDGET,
          "data shed at 100% of the budget");
    CHECK(e.air_shed() == 2, "sheds counted");
    now += 3600000;
    CHECK(e.send_packet(data.data(), data.size(), now) == TunnelEngine::SEND_QUEUED,
          "budget returns after an hour");
}

static void test_peer_tables_bounded() {
    FakeLink l;
    l.own_key = hexkey(0x01);
    TunnelEngine::Config cfg = quiet_cfg();
    cfg.peer_ttl_ms = 600000;
    TunnelEngine e(l, sha256_host::sha256, cfg);
    e.start(0);
    for (int i = 0; i < 12; ++i) {
        std::string t = "Gw" + std::to_string(i) + ": RNSBIND:" + hexkey((uint8_t)(0x20 + i * 8)) + ":R";
        e.on_channel_text(t.c_str(), (uint32_t)i * 1000);
    }
    CHECK(e.peer_count() == TunnelEngine::MAX_PEERS, "peer table is capped");

    // Routes are capped too, and go away with their peer.
    for (int i = 0; i < 100; ++i) {
        Bytes ann = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, (uint8_t)(i * 2 + 1), 0, 60);
        e.on_channel_text(("Gw11: " + encode_channel_fragment(0, 5000 + (uint32_t)i, 1, ann.data(), ann.size())).c_str(), 20000);
        Bytes got;
        e.pop_received(got);
    }
    CHECK(e.route_count() == TunnelEngine::MAX_ROUTES, "route table is capped");
    run(e, l, 20000, 20000 + 600000 + 60000);
    CHECK(e.peer_count() == 0 && e.route_count() == 0, "silent peers expire and take their routes along");
}

int main() {
    test_text_size();
    test_fragments_and_pacing();
    test_packet_ids();
    test_reassembly_and_dedup();
    test_two_lossy_copies_complete();
    test_reassembly_limits();
    test_discovery();
    test_direct_routing_with_ack();
    test_direct_retry_and_fallback();
    test_reply_routes_are_prebound();
    test_route_by_transport_node();
    test_mixed_direct_and_channel_join();
    test_send_limits();
    test_air_budget();
    test_peer_tables_bounded();
    if (g_fail) { std::fprintf(stderr, "test_tunnel_engine: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_tunnel_engine: all tests passed\n");
    return 0;
}
