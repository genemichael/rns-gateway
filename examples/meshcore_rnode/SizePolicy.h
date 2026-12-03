/*
 * SizePolicy.h - what a MeshCore RNode lets onto the mesh.
 *
 * The aim: LXMF messages that fit one packet may use the MeshCore network.
 * Nothing larger may. Enforced on the Reticulum wire format, without running
 * Reticulum:
 *
 *   - link packets whose context byte marks a resource transfer are dropped
 *     (advertisement, parts, requests, hashmap updates, proofs);
 *   - every link has a byte budget per rolling window, as a backstop;
 *   - announces are rate limited per destination and in total;
 *   - path requests are rate limited per queried destination.
 *
 * Wire format read (RNS/Packet.py):
 *   byte 0  flags: bit7 IFAC, bit6 header type, bit5 context flag,
 *                  bit4 transport type, bits3-2 dest type, bits1-0 packet type
 *   byte 1  hops
 *   then    one 16-byte address (header type 0) or two (header type 1; the
 *           destination is the second)
 *   then    1 context byte, then the payload
 * The context byte is in the clear even on a link.
 *
 * Pure logic, no Arduino / MeshCore / Reticulum deps. Time is passed in, and
 * SHA-256 is injected, so it host-tests alongside the tunnel codec:
 *   ./scripts/run_rnode_host_tests.sh
 *
 * The aggregate hourly airtime budget is NOT here. It belongs to the tunnel
 * engine, which knows the real fragment bytes it puts on air.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MESHCORE_RNODE_SIZE_POLICY_H
#define MESHCORE_RNODE_SIZE_POLICY_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "MeshCoreTunnelCodec.h"

namespace MeshCoreRNode {

// Reticulum packet context values (RNS/Packet.py).
namespace Ctx {
static constexpr uint8_t GENERIC       = 0x00;   // "NONE" in Reticulum; renamed to stay clear of platform macros
static constexpr uint8_t RESOURCE      = 0x01;   // resource part
static constexpr uint8_t RESOURCE_ADV  = 0x02;   // resource advertisement
static constexpr uint8_t RESOURCE_REQ  = 0x03;   // resource part request
static constexpr uint8_t RESOURCE_HMU  = 0x04;   // resource hashmap update
static constexpr uint8_t RESOURCE_PRF  = 0x05;   // resource proof
static constexpr uint8_t RESOURCE_ICL  = 0x06;   // initiator cancel
static constexpr uint8_t RESOURCE_RCL  = 0x07;   // receiver cancel
static constexpr uint8_t KEEPALIVE     = 0xFA;
static constexpr uint8_t LINKIDENTIFY  = 0xFB;
static constexpr uint8_t LINKCLOSE     = 0xFC;
static constexpr uint8_t LINKPROOF     = 0xFD;
static constexpr uint8_t LRRTT         = 0xFE;
static constexpr uint8_t LRPROOF       = 0xFF;
} // namespace Ctx

static constexpr size_t RNS_MTU          = 500;   // RNS/Reticulum.py MTU
static constexpr size_t RNS_ADDR_LEN     = MeshCoreTunnel::RNS_DST_LEN;
static constexpr size_t LINK_ECPUB_SIZE  = 64;    // RNS/Link.py ECPUBSIZE

class SizePolicy {
public:
    // SHA-256 of (data, len) into out[32]. Supplied by the platform.
    typedef void (*Sha256Fn)(const uint8_t* data, size_t len, uint8_t out[32]);

    struct Config {
        // Per-link byte budget over a rolling window. 0 bytes = no budget.
        uint32_t link_budget_bytes   = 15000;
        uint32_t link_window_ms      = 600000;     // ten minutes

        // Announces: one per destination per interval, and a cap per hour.
        uint32_t announce_per_dest_ms = 300000;    // five minutes
        uint8_t  announce_per_hour    = 4;

        // Path requests, per queried destination: a burst of this many may
        // go at once, then one more per interval. The answer to a path
        // request is several fragments and losing one loses the answer; the
        // app then asks again within seconds. A flat one-per-minute rule
        // turned one lost fragment into a minute with no route (seen on the
        // bench 2026-12-03, and on the gateways before that).
        uint8_t  path_req_burst       = 3;
        uint32_t path_req_per_dest_ms = 60000;

        // A path request heard from the mesh for one of the app's
        // destinations makes the app answer with an announce. That answer is
        // let through once, outside both announce limits, if it follows the
        // request within this time. Without it a peer that lost its path
        // could not reach the app until the announce interval ran out.
        // Same rule and number as the gateway. 0 = no bypass.
        uint32_t path_response_bypass_ms = 15000;

        // TEST OVERRIDE. Turns the announce and path-request limits off. The
        // resource block and the link budget stay on. Must never ship: the
        // role sets it only from a build flag in platformio.local.ini.
        bool     rate_limits_off      = false;
    };

    enum Verdict { ALLOW, DROP };

    // Named WHY_* because <unistd.h> defines R_OK as a macro.
    enum Reason {
        WHY_OK = 0,
        WHY_RUNT,              // too short to be a Reticulum packet
        WHY_OVERSIZE,          // longer than the Reticulum MTU
        WHY_IFAC,              // interface access code set: packet is masked, unreadable
        WHY_RESOURCE,          // link packet that belongs to a resource transfer
        WHY_LINK_BUDGET,       // link's byte budget for the window is spent
        WHY_ANNOUNCE_DEST,     // this destination announced too recently
        WHY_ANNOUNCE_HOUR,     // hourly announce cap reached
        WHY_PATH_REQ,          // this destination was queried too recently
        WHY_GROUP,             // GROUP destinations are not carried
        WHY_COUNT
    };

    struct Decision {
        Verdict verdict;
        Reason  reason;
    };

    SizePolicy(Sha256Fn sha256, const Config& cfg) : _sha(sha256), _cfg(cfg) {}

    // A packet the app wants on the mesh. DROP means: do not transmit.
    Decision check_outgoing(const uint8_t* data, size_t len, uint32_t now_ms);

    // A packet rebuilt from the mesh. DROP means: do not hand it to the app.
    Decision check_incoming(const uint8_t* data, size_t len, uint32_t now_ms);

    static const char* reason_text(Reason r);

    // Per-reason drop counters and the last drop, for the status screen.
    uint32_t dropped(Reason r) const { return (r < WHY_COUNT) ? _dropped[r] : 0; }
    uint32_t dropped_total() const;
    uint32_t path_responses_allowed() const { return _path_responses; }
    Reason   last_drop() const { return _last_drop; }

    size_t   link_count() const { return _links.size(); }
    // Bytes this link has used in the current window; 0 if unknown.
    uint32_t link_bytes_used(const uint8_t link_id[RNS_ADDR_LEN], uint32_t now_ms);

    // Compute the link id of a LINKREQUEST packet the way Reticulum does
    // (Link.link_id_from_lr_packet): truncated SHA-256 over the hashable part,
    // with the trailing link-MTU signalling bytes removed. False if the packet
    // is not a well-formed LINKREQUEST.
    static bool link_id_of_request(const uint8_t* data, size_t len, Sha256Fn sha,
                                   uint8_t out[RNS_ADDR_LEN]);

    static const size_t MAX_LINKS      = 16;
    static const size_t MAX_DESTS      = 16;   // per limiter table
    static const size_t BUDGET_BUCKETS = 10;

private:
    struct Parsed {
        uint8_t        ptype, dtype, context;
        const uint8_t* dest;          // RNS_ADDR_LEN bytes
    };
    struct LinkEntry {
        uint8_t  id[RNS_ADDR_LEN];
        uint32_t seq;                              // insertion order, for eviction
        uint32_t bucket_bytes[BUDGET_BUCKETS];
        uint32_t bucket_epoch[BUDGET_BUCKETS];     // window slice each bucket holds
    };
    struct DestEntry {
        uint8_t  dest[RNS_ADDR_LEN];
        uint32_t last_ms;
    };
    struct BucketEntry {
        uint8_t  dest[RNS_ADDR_LEN];
        uint8_t  tokens;
        uint32_t refill_ms;          // when the bucket last gained (or was full)
        uint32_t used_ms;            // last time a token was taken, for eviction
    };

    Decision allow() { return Decision{ALLOW, WHY_OK}; }
    Decision drop(Reason r);
    Reason   precheck(const uint8_t* data, size_t len, Parsed& p) const;

    LinkEntry* find_link(const uint8_t* id);
    LinkEntry* add_link(const uint8_t* id);
    uint32_t   link_used(LinkEntry& e, uint32_t now_ms);
    void       link_charge(LinkEntry& e, uint32_t now_ms, uint32_t bytes);
    void       register_request(const uint8_t* data, size_t len);

    bool path_req_gate(const uint8_t* target, uint32_t now_ms);

    // true = allowed now (and recorded); false = too soon.
    static bool dest_gate(std::vector<DestEntry>& table, const uint8_t* dest,
                          uint32_t now_ms, uint32_t interval_ms);

    Sha256Fn _sha;
    Config   _cfg;

    std::vector<LinkEntry> _links;
    uint32_t               _link_seq = 0;
    std::vector<DestEntry> _announce_dests;
    std::vector<BucketEntry> _path_req_dests;
    std::vector<DestEntry> _path_resp_pending;     // targets of path requests heard, with time heard
    std::vector<uint32_t>  _announce_times;        // within the last hour

    uint32_t _dropped[WHY_COUNT] = {0};
    Reason   _last_drop = WHY_OK;
    uint32_t _path_responses = 0;
};

} // namespace MeshCoreRNode

#endif // MESHCORE_RNODE_SIZE_POLICY_H
