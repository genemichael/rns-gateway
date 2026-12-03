/*
 * Host tests for SizePolicy, the outbound gate of the MeshCore RNode.
 * Run: ./scripts/run_rnode_host_tests.sh
 *
 * Packet layout (RNS/Packet.py):
 *   one address : [flags][hops][dest:16][context][payload...]
 *   two address : [flags][hops][transport:16][dest:16][context][payload...]
 * flags: bit7 IFAC, bit6 header type, bits 3-2 dest type, bits 1-0 packet type.
 */
#include "SizePolicy.h"
#include "sha256_host.h"

#include <cstdio>
#include <cstring>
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

static const uint32_t MIN = 60000;

static Bytes addr(uint8_t seed) {
    Bytes a(16);
    for (int i = 0; i < 16; ++i) a[i] = (uint8_t)(seed + i);
    return a;
}

// Build a packet of exactly total_len bytes (padded with filler payload).
static Bytes pkt(uint8_t ptype, uint8_t dtype, const Bytes& dest, uint8_t context,
                 size_t total_len = 0, bool two_addr = false) {
    Bytes p;
    p.push_back((uint8_t)((ptype & 3) | ((dtype & 3) << 2) | (two_addr ? 0x40 : 0)));
    p.push_back(0);
    if (two_addr) { Bytes t = addr(0xA0); p.insert(p.end(), t.begin(), t.end()); }
    p.insert(p.end(), dest.begin(), dest.end());
    p.push_back(context);
    while (p.size() < total_len) p.push_back((uint8_t)p.size());
    return p;
}

static SizePolicy make(SizePolicy::Config cfg = SizePolicy::Config()) {
    return SizePolicy(sha256_host::sha256, cfg);
}
static bool out_ok(SizePolicy& s, const Bytes& p, uint32_t now) {
    return s.check_outgoing(p.data(), p.size(), now).verdict == SizePolicy::ALLOW;
}
static SizePolicy::Reason out_why(SizePolicy& s, const Bytes& p, uint32_t now) {
    return s.check_outgoing(p.data(), p.size(), now).reason;
}
static bool in_ok(SizePolicy& s, const Bytes& p, uint32_t now = 0) {
    return s.check_incoming(p.data(), p.size(), now).verdict == SizePolicy::ALLOW;
}

static void test_sha256() {
    uint8_t d[32];
    sha256_host::sha256((const uint8_t*)"abc", 3, d);
    const uint8_t want[4] = {0xba, 0x78, 0x16, 0xbf};
    CHECK(std::memcmp(d, want, 4) == 0, "sha256(abc) prefix");
    Bytes long_in(200, 'a');   // crosses block boundaries
    sha256_host::sha256(long_in.data(), long_in.size(), d);
    // python3 -c "import hashlib;print(hashlib.sha256(b'a'*200).hexdigest()[:8])" -> c2a908d9
    const uint8_t want2[4] = {0xc2, 0xa9, 0x08, 0xd9};
    CHECK(std::memcmp(d, want2, 4) == 0, "sha256(200 x a) prefix");
}

// Golden values produced by Reticulum 1.6.2 itself:
//   Link.link_id_from_lr_packet(Packet.unpack(raw)) for the three packets
//   below gives c4574ed80edaa528e634cc419335e114 every time.
static void test_link_id_matches_reticulum() {
    const uint8_t want[16] = {0xc4, 0x57, 0x4e, 0xd8, 0x0e, 0xda, 0xa5, 0x28,
                              0xe6, 0x34, 0xcc, 0x41, 0x93, 0x35, 0xe1, 0x14};
    Bytes dest(16), tid(16), keys(64);
    for (int i = 0; i < 16; ++i) { dest[i] = (uint8_t)(0x10 + i); tid[i] = (uint8_t)(0xA0 + i); }
    for (int i = 0; i < 64; ++i) keys[i] = (uint8_t)(i * 3 + 1);
    const Bytes sig{0x20, 0x01, 0xF4};   // link MTU signalling bytes

    Bytes h1_sig{0x02, 0x00};
    h1_sig.insert(h1_sig.end(), dest.begin(), dest.end());
    h1_sig.push_back(0x00);
    h1_sig.insert(h1_sig.end(), keys.begin(), keys.end());
    Bytes h1_nosig = h1_sig;
    h1_sig.insert(h1_sig.end(), sig.begin(), sig.end());

    Bytes h2_sig{0x52, 0x03};
    h2_sig.insert(h2_sig.end(), tid.begin(), tid.end());
    h2_sig.insert(h2_sig.end(), dest.begin(), dest.end());
    h2_sig.push_back(0x00);
    h2_sig.insert(h2_sig.end(), keys.begin(), keys.end());
    h2_sig.insert(h2_sig.end(), sig.begin(), sig.end());

    uint8_t id[16];
    CHECK(SizePolicy::link_id_of_request(h1_sig.data(), h1_sig.size(), sha256_host::sha256, id) &&
          std::memcmp(id, want, 16) == 0, "link id, one address, with MTU signalling");
    CHECK(SizePolicy::link_id_of_request(h1_nosig.data(), h1_nosig.size(), sha256_host::sha256, id) &&
          std::memcmp(id, want, 16) == 0, "link id, one address, no signalling");
    CHECK(SizePolicy::link_id_of_request(h2_sig.data(), h2_sig.size(), sha256_host::sha256, id) &&
          std::memcmp(id, want, 16) == 0, "link id, two addresses (via transport)");

    Bytes not_lr = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, dest, 0, 90);
    CHECK(!SizePolicy::link_id_of_request(not_lr.data(), not_lr.size(), sha256_host::sha256, id),
          "DATA is not a link request");
    Bytes short_lr = pkt(RNS_PTYPE_LINK_REQ, RNS_DTYPE_SINGLE, dest, 0, 60);
    CHECK(!SizePolicy::link_id_of_request(short_lr.data(), short_lr.size(), sha256_host::sha256, id),
          "truncated link request rejected");
}

static void test_shape_checks() {
    SizePolicy s = make();
    Bytes runt(18, 0);
    CHECK(out_why(s, runt, 0) == SizePolicy::WHY_RUNT, "18 bytes is a runt");
    Bytes two_runt = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, addr(1), 0, 0, true);
    two_runt.resize(34);
    CHECK(out_why(s, two_runt, 0) == SizePolicy::WHY_RUNT, "two-address packet without context is a runt");
    CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, addr(1), 0, 500), 0), "500 bytes passes");
    CHECK(out_why(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, addr(1), 0, 501), 0) ==
          SizePolicy::WHY_OVERSIZE, "501 bytes dropped");
    Bytes ifac = pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, addr(1), 0, 100);
    ifac[0] |= 0x80;
    CHECK(out_why(s, ifac, 0) == SizePolicy::WHY_IFAC, "IFAC packet dropped outbound");
    CHECK(!in_ok(s, ifac), "IFAC packet dropped inbound");
    CHECK(s.dropped(SizePolicy::WHY_IFAC) == 2 && s.last_drop() == SizePolicy::WHY_IFAC,
          "drops are counted by reason");
}

static void test_resource_block() {
    SizePolicy s = make();
    const Bytes link = addr(0x40);
    // Every context value on a link DATA packet: 0x01..0x05 are the resource transfer.
    // One link per value, so the byte budget stays out of this test.
    for (int c = 0; c <= 0xFF; ++c) {
        Bytes p = pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, addr((uint8_t)c), (uint8_t)c, 60);
        bool blocked = (c >= 0x01 && c <= 0x05);
        SizePolicy::Decision d = s.check_outgoing(p.data(), p.size(), 0);
        if (blocked) CHECK(d.verdict == SizePolicy::DROP && d.reason == SizePolicy::WHY_RESOURCE,
                           "resource context dropped outbound");
        else         CHECK(d.verdict == SizePolicy::ALLOW, "non-resource context passes outbound");
        CHECK(in_ok(s, p) == !blocked, "inbound mirrors the resource block");
    }
    // A resource proof is a PROOF packet on the link.
    CHECK(out_why(s, pkt(RNS_PTYPE_PROOF, RNS_DTYPE_LINK, link, Ctx::RESOURCE_PRF, 80), 0) ==
          SizePolicy::WHY_RESOURCE, "resource proof dropped");
    // Same context on a two-address packet (sent via a transport node).
    CHECK(out_why(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::RESOURCE_ADV, 120, true), 0) ==
          SizePolicy::WHY_RESOURCE, "resource advertisement dropped with two addresses");
    // Context byte only means "resource" on a link. An opportunistic packet's
    // context is not a link context and its first payload byte is ciphertext.
    CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, addr(9), 0x02, 200), 0),
          "context 0x02 to a SINGLE destination is not a resource");
}

static void test_single_packet_lxmf_passes() {
    SizePolicy s = make();
    const Bytes link = addr(0x50);
    // Largest LXMF message in one link packet: 431 byte link MDU + 19 byte header.
    CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::GENERIC, 450), 0),
          "full single-packet LXMF message over a link passes");
    CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_SINGLE, addr(7), Ctx::GENERIC, 420), 0),
          "opportunistic LXMF message passes");
    CHECK(out_ok(s, pkt(RNS_PTYPE_PROOF, RNS_DTYPE_LINK, link, Ctx::LRPROOF, 118), 0),
          "link request proof passes");
    CHECK(out_ok(s, pkt(RNS_PTYPE_PROOF, RNS_DTYPE_SINGLE, addr(8), Ctx::GENERIC, 83), 0),
          "delivery proof passes");
    CHECK(out_why(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_GROUP, addr(6), Ctx::GENERIC, 100), 0) ==
          SizePolicy::WHY_GROUP, "group data dropped");
}

static void test_link_budget() {
    SizePolicy s = make();                       // 15000 bytes per 10 minutes
    const Bytes link = addr(0x60);
    const Bytes other = addr(0x70);
    const Bytes msg = pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::GENERIC, 450);

    // 33 x 450 = 14850 fits, the 34th would reach 15300.
    for (int i = 0; i < 33; ++i) CHECK(out_ok(s, msg, 1000), "packet inside the budget passes");
    CHECK(s.link_bytes_used(link.data(), 1000) == 14850, "budget counts packet bytes");
    CHECK(out_why(s, msg, 1000) == SizePolicy::WHY_LINK_BUDGET, "packet over the budget dropped");
    CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::GENERIC, 150), 1000),
          "a smaller packet that still fits passes");            // 15000 exactly
    CHECK(out_why(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::GENERIC, 20), 1000) ==
          SizePolicy::WHY_LINK_BUDGET, "budget is exact");

    // A link must still be able to stay alive and close.
    CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::KEEPALIVE, 20), 1000),
          "keepalive passes a spent budget");
    CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::LINKCLOSE, 36), 1000),
          "link close passes a spent budget");
    CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::RESOURCE_RCL, 52), 1000),
          "resource cancel passes a spent budget");

    // Budgets are per link.
    CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, other, Ctx::GENERIC, 450), 1000),
          "another link has its own budget");

    // Rolling: still spent at 9 minutes, free again once the bytes age out.
    CHECK(!out_ok(s, msg, 1000 + 9 * MIN), "still spent inside the window");
    CHECK(out_ok(s, msg, 1000 + 10 * MIN + 1), "budget returns after ten minutes");
}

static void test_budget_rolls_per_slice() {
    SizePolicy s = make();
    const Bytes link = addr(0x61);
    const Bytes msg = pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::GENERIC, 500);
    // 10 packets in minute 0, 20 packets in minute 5: 15000 bytes in total.
    for (int i = 0; i < 10; ++i) CHECK(out_ok(s, msg, 10), "minute 0 traffic");
    for (int i = 0; i < 20; ++i) CHECK(out_ok(s, msg, 5 * MIN + 10), "minute 5 traffic");
    CHECK(!out_ok(s, msg, 9 * MIN), "full at minute 9");
    // At minute 10 only the minute-0 bytes have aged out.
    CHECK(s.link_bytes_used(link.data(), 10 * MIN + 10) == 10000, "minute-0 bytes rolled off");
    for (int i = 0; i < 10; ++i) CHECK(out_ok(s, msg, 10 * MIN + 10), "freed bytes usable");
    CHECK(!out_ok(s, msg, 10 * MIN + 20), "and no more than that");
}

static void test_link_request_registers() {
    SizePolicy s = make();
    Bytes lr = pkt(RNS_PTYPE_LINK_REQ, RNS_DTYPE_SINGLE, addr(0x10), 0, 86);
    uint8_t id[16];
    CHECK(SizePolicy::link_id_of_request(lr.data(), lr.size(), sha256_host::sha256, id), "lr id");

    CHECK(out_ok(s, lr, 0), "outgoing link request passes");
    CHECK(s.link_count() == 1 && s.link_bytes_used(id, 0) == 86,
          "outgoing link request opens the link's budget");

    // A peer dialling the app: the link id is learned from the inbound request.
    SizePolicy r = make();
    CHECK(in_ok(r, lr), "incoming link request is delivered");
    CHECK(r.link_count() == 1, "incoming link request registers the link");
    Bytes reply = pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, Bytes(id, id + 16), Ctx::GENERIC, 300);
    CHECK(out_ok(r, reply, 0) && r.link_count() == 1 && r.link_bytes_used(id, 0) == 300,
          "reply on that link is charged to it");
}

static void test_link_table_bounded() {
    SizePolicy s = make();
    for (int i = 0; i < 40; ++i)
        CHECK(out_ok(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, addr((uint8_t)(i * 5 + 1)), Ctx::GENERIC, 100),
                     (uint32_t)i), "many links pass");
    CHECK(s.link_count() == SizePolicy::MAX_LINKS, "link table is capped");
    // The newest link is still tracked, the oldest was evicted.
    CHECK(s.link_bytes_used(addr((uint8_t)(39 * 5 + 1)).data(), 40) == 100, "newest link kept");
    CHECK(s.link_bytes_used(addr(1).data(), 40) == 0, "oldest link evicted");
}

static void test_announce_limits() {
    SizePolicy s = make();    // one per destination per 5 min, four per hour
    const Bytes a = addr(0x01), b = addr(0x21), c = addr(0x41), d = addr(0x61), e = addr(0x81);
    auto ann = [](const Bytes& dst) { return pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, dst, 0, 167); };

    CHECK(out_ok(s, ann(a), 0), "first announce passes");
    CHECK(out_why(s, ann(a), 4 * MIN) == SizePolicy::WHY_ANNOUNCE_DEST, "same destination inside five minutes dropped");
    CHECK(out_ok(s, ann(b), 4 * MIN), "another destination passes");
    CHECK(out_ok(s, ann(a), 5 * MIN), "same destination after five minutes passes");
    CHECK(out_ok(s, ann(c), 6 * MIN), "fourth announce of the hour passes");
    CHECK(out_why(s, ann(d), 7 * MIN) == SizePolicy::WHY_ANNOUNCE_HOUR, "fifth announce of the hour dropped");
    CHECK(out_why(s, ann(a), 30 * MIN) == SizePolicy::WHY_ANNOUNCE_HOUR, "hourly cap holds for known destinations too");
    // A dropped announce must not reset the destination's own timer.
    CHECK(out_ok(s, ann(d), 60 * MIN + 1), "cap frees as the first announce ages out");
    CHECK(out_why(s, ann(e), 60 * MIN + 2) == SizePolicy::WHY_ANNOUNCE_HOUR, "only one slot freed");
    CHECK(out_ok(s, ann(e), 64 * MIN + 1), "next slot frees when the second announce ages out");

    // Inbound announces are never limited: they are other people's.
    for (int i = 0; i < 20; ++i) CHECK(in_ok(s, ann(a)), "inbound announce delivered");
}

static void test_announce_two_address() {
    SizePolicy s = make();
    Bytes a1 = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, addr(0x33), 0, 180, true);
    CHECK(out_ok(s, a1, 0), "two-address announce passes");
    CHECK(out_why(s, pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, addr(0x33), 0, 167), MIN) ==
          SizePolicy::WHY_ANNOUNCE_DEST, "limiter keys on the destination, not the transport id");
}

static void test_path_request_limit() {
    SizePolicy s = make();
    const Bytes well_known = addr(0xEE);   // rnstransport.path.request, same for every request
    auto req = [&](uint8_t target_seed) {
        Bytes p = pkt(RNS_PTYPE_DATA, RNS_DTYPE_PLAIN, well_known, 0);
        Bytes t = addr(target_seed);
        p.insert(p.end(), t.begin(), t.end());
        for (int i = 0; i < 16; ++i) p.push_back((uint8_t)i);   // request tag
        return p;
    };
    // A burst of three for one target, as an app retrying a lost answer sends.
    CHECK(out_ok(s, req(1), 0), "first path request passes");
    CHECK(out_ok(s, req(1), 7000), "retry after 7 s passes");
    CHECK(out_ok(s, req(1), 14000), "second retry passes");
    CHECK(out_why(s, req(1), 21000) == SizePolicy::WHY_PATH_REQ, "fourth inside the minute dropped");
    CHECK(out_ok(s, req(2), 21000), "another target has its own allowance");
    // Then one per minute.
    CHECK(out_ok(s, req(1), 60000), "one more a minute after the burst began");
    CHECK(out_why(s, req(1), 61000) == SizePolicy::WHY_PATH_REQ, "and only one");
    CHECK(out_ok(s, req(1), 120000), "one per minute sustained");
    // A quiet target gets its full burst back, and no more than that.
    for (int i = 0; i < 3; ++i) CHECK(out_ok(s, req(1), 1000000 + (uint32_t)i), "burst restored after quiet");
    CHECK(out_why(s, req(1), 1000010) == SizePolicy::WHY_PATH_REQ, "burst is capped at three");
}

static void test_path_response_bypass() {
    SizePolicy s = make();
    const Bytes mine = addr(0x01), other = addr(0x21);
    const Bytes well_known = addr(0xEE);
    auto ann = [](const Bytes& dst) { return pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, dst, 0, 167); };
    auto req = [&](const Bytes& target) {
        Bytes p = pkt(RNS_PTYPE_DATA, RNS_DTYPE_PLAIN, well_known, 0);
        p.insert(p.end(), target.begin(), target.end());
        for (int i = 0; i < 16; ++i) p.push_back((uint8_t)i);
        return p;
    };
    CHECK(out_ok(s, ann(mine), 0), "first announce");
    CHECK(!out_ok(s, ann(mine), MIN), "second announce inside the interval is dropped");

    // A peer asks for the app's destination; the app's answer gets through.
    CHECK(s.check_incoming(req(mine).data(), req(mine).size(), 2 * MIN).verdict == SizePolicy::ALLOW,
          "inbound path request delivered");
    CHECK(out_ok(s, ann(mine), 2 * MIN + 3000), "announce answering a path request passes");
    CHECK(s.path_responses_allowed() == 1, "path response counted");
    CHECK(!out_ok(s, ann(mine), 2 * MIN + 4000), "one answer per request");

    // The bypass is for the destination that was asked for, and only briefly.
    s.check_incoming(req(mine).data(), req(mine).size(), 3 * MIN);
    CHECK(out_ok(s, ann(other), 3 * MIN + 1000), "other destination uses its own first slot");
    s.check_incoming(req(other).data(), req(other).size(), 4 * MIN);
    CHECK(!out_ok(s, ann(other), 4 * MIN + 16000), "answer later than 15 s is not a path response");

    // Path responses do not eat the hourly cap of four.
    SizePolicy t = make();
    for (int i = 0; i < 6; ++i) {
        const uint32_t at = (uint32_t)i * MIN;
        t.check_incoming(req(mine).data(), req(mine).size(), at);
        CHECK(out_ok(t, ann(mine), at + 1000), "repeated path responses pass");
    }
    CHECK(out_ok(t, ann(addr(0x41)), 6 * MIN), "hourly cap untouched by path responses");
}

static void test_override() {
    SizePolicy::Config cfg;
    cfg.rate_limits_off = true;
    SizePolicy s = make(cfg);
    Bytes ann = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, addr(1), 0, 167);
    for (int i = 0; i < 20; ++i) CHECK(out_ok(s, ann, (uint32_t)i), "override lifts announce limits");
    // The override is for rate limits only.
    CHECK(out_why(s, pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, addr(2), Ctx::RESOURCE_ADV, 100), 0) ==
          SizePolicy::WHY_RESOURCE, "override keeps the resource block");
    const Bytes msg = pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, addr(3), Ctx::GENERIC, 500);
    for (int i = 0; i < 30; ++i) out_ok(s, msg, 0);
    CHECK(out_why(s, msg, 0) == SizePolicy::WHY_LINK_BUDGET, "override keeps the link budget");
}

static void test_clock_wrap() {
    // millis() wraps after 49.7 days. Limits must not lock up across the wrap.
    SizePolicy s = make();
    const uint32_t before = 0xFFFFFFFFu - 2 * MIN;
    Bytes ann = pkt(RNS_PTYPE_ANNOUNCE, RNS_DTYPE_SINGLE, addr(1), 0, 167);
    CHECK(out_ok(s, ann, before), "announce before wrap");
    CHECK(!out_ok(s, ann, before + 3 * MIN), "still limited just after wrap");
    CHECK(out_ok(s, ann, before + 5 * MIN), "limit expires across the wrap");

    const Bytes link = addr(0x90);
    const Bytes msg = pkt(RNS_PTYPE_DATA, RNS_DTYPE_LINK, link, Ctx::GENERIC, 500);
    for (int i = 0; i < 30; ++i) out_ok(s, msg, before);
    CHECK(out_ok(s, msg, before + 11 * MIN), "link budget usable after the wrap");
}

int main() {
    test_sha256();
    test_link_id_matches_reticulum();
    test_shape_checks();
    test_resource_block();
    test_single_packet_lxmf_passes();
    test_link_budget();
    test_budget_rolls_per_slice();
    test_link_request_registers();
    test_link_table_bounded();
    test_announce_limits();
    test_announce_two_address();
    test_path_request_limit();
    test_path_response_bypass();
    test_override();
    test_clock_wrap();
    if (g_fail) { std::fprintf(stderr, "test_size_policy: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_size_policy: all tests passed\n");
    return 0;
}
