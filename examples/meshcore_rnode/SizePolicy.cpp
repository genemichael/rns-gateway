/*
 * SizePolicy.cpp - see SizePolicy.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include "SizePolicy.h"

#include <cstring>

namespace MeshCoreRNode {

using namespace MeshCoreTunnel;   // RNS_PTYPE_*, RNS_DTYPE_*, codec helpers

namespace {

const uint32_t HOUR_MS = 3600000UL;

bool is_resource_context(uint8_t c) {
    return c >= Ctx::RESOURCE && c <= Ctx::RESOURCE_PRF;
}

// Link housekeeping that must always get through so a link can settle, stay
// alive and close cleanly. Counted against the budget, never dropped by it.
bool is_budget_exempt(uint8_t c) {
    return c == Ctx::RESOURCE_ICL || c == Ctx::RESOURCE_RCL || c == Ctx::KEEPALIVE ||
           c == Ctx::LINKCLOSE || c == Ctx::LRRTT;
}

} // namespace

const char* SizePolicy::reason_text(Reason r) {
    switch (r) {
        case WHY_OK:            return "ok";
        case WHY_RUNT:          return "too short";
        case WHY_OVERSIZE:      return "over MTU";
        case WHY_IFAC:          return "IFAC set";
        case WHY_RESOURCE:      return "resource transfer";
        case WHY_LINK_BUDGET:   return "link budget spent";
        case WHY_ANNOUNCE_DEST: return "announce too soon";
        case WHY_ANNOUNCE_HOUR: return "announce hourly cap";
        case WHY_PATH_REQ:      return "path request too soon";
        case WHY_GROUP:         return "group destination";
        default:              return "?";
    }
}

uint32_t SizePolicy::dropped_total() const {
    uint32_t t = 0;
    for (size_t i = 0; i < WHY_COUNT; ++i) t += _dropped[i];
    return t;
}

SizePolicy::Decision SizePolicy::drop(Reason r) {
    _dropped[r]++;
    _last_drop = r;
    return Decision{DROP, r};
}

SizePolicy::Reason SizePolicy::precheck(const uint8_t* data, size_t len, Parsed& p) const {
    // flags + hops + one address + context
    if (data == nullptr || len < 2 + RNS_ADDR_LEN + 1) return WHY_RUNT;
    if (len > RNS_MTU) return WHY_OVERSIZE;
    if (data[0] & 0x80) return WHY_IFAC;

    const bool two_addr = (data[0] & 0x40) != 0;
    const size_t dest_off = two_addr ? 2 + RNS_ADDR_LEN : 2;
    const size_t ctx_off  = dest_off + RNS_ADDR_LEN;
    if (len < ctx_off + 1) return WHY_RUNT;

    p.ptype   = data[0] & 0x03;
    p.dtype   = (data[0] >> 2) & 0x03;
    p.dest    = data + dest_off;
    p.context = data[ctx_off];
    return WHY_OK;
}

bool SizePolicy::link_id_of_request(const uint8_t* data, size_t len, Sha256Fn sha,
                                    uint8_t out[RNS_ADDR_LEN]) {
    if (data == nullptr || sha == nullptr || len < 2) return false;
    if ((data[0] & 0x03) != RNS_PTYPE_LINK_REQ) return false;
    const bool two_addr = (data[0] & 0x40) != 0;
    // Hashable part: [flags & 0x0F] + everything from the destination address on.
    const size_t start    = two_addr ? 2 + RNS_ADDR_LEN : 2;
    const size_t data_off = start + RNS_ADDR_LEN + 1;        // after dest + context
    if (len < data_off + LINK_ECPUB_SIZE) return false;
    // Bytes after the two public keys are link-MTU signalling and are not
    // part of the link id (Link.link_id_from_lr_packet).
    const size_t end = data_off + LINK_ECPUB_SIZE;

    std::vector<uint8_t> pre;
    pre.reserve(1 + (end - start));
    pre.push_back((uint8_t)(data[0] & 0x0F));
    pre.insert(pre.end(), data + start, data + end);

    uint8_t digest[32];
    sha(pre.data(), pre.size(), digest);
    std::memcpy(out, digest, RNS_ADDR_LEN);
    return true;
}

// ── link table ──────────────────────────────────────────────────────────────

SizePolicy::LinkEntry* SizePolicy::find_link(const uint8_t* id) {
    for (auto& e : _links)
        if (std::memcmp(e.id, id, RNS_ADDR_LEN) == 0) return &e;
    return nullptr;
}

SizePolicy::LinkEntry* SizePolicy::add_link(const uint8_t* id) {
    if (LinkEntry* e = find_link(id)) return e;
    if (_links.size() >= MAX_LINKS) {
        size_t oldest = 0;
        for (size_t i = 1; i < _links.size(); ++i)
            if ((int32_t)(_links[i].seq - _links[oldest].seq) < 0) oldest = i;
        _links.erase(_links.begin() + (long)oldest);
    }
    LinkEntry e;
    std::memcpy(e.id, id, RNS_ADDR_LEN);
    e.seq = _link_seq++;
    for (size_t i = 0; i < BUDGET_BUCKETS; ++i) { e.bucket_bytes[i] = 0; e.bucket_epoch[i] = 0; }
    _links.push_back(e);
    return &_links.back();
}

// The window is cut into BUDGET_BUCKETS slices. A bucket counts only while
// its slice is one of the most recent BUDGET_BUCKETS, so usage rolls off one
// slice (a minute, for a ten-minute window) at a time.
uint32_t SizePolicy::link_used(LinkEntry& e, uint32_t now_ms) {
    uint32_t slice = _cfg.link_window_ms / BUDGET_BUCKETS;
    if (slice == 0) slice = 1;
    const uint32_t epoch = now_ms / slice;
    uint32_t used = 0;
    for (size_t i = 0; i < BUDGET_BUCKETS; ++i)
        if (e.bucket_bytes[i] != 0 && (uint32_t)(epoch - e.bucket_epoch[i]) < BUDGET_BUCKETS)
            used += e.bucket_bytes[i];
    return used;
}

void SizePolicy::link_charge(LinkEntry& e, uint32_t now_ms, uint32_t bytes) {
    uint32_t slice = _cfg.link_window_ms / BUDGET_BUCKETS;
    if (slice == 0) slice = 1;
    const uint32_t epoch = now_ms / slice;
    const size_t idx = epoch % BUDGET_BUCKETS;
    if (e.bucket_epoch[idx] != epoch) { e.bucket_epoch[idx] = epoch; e.bucket_bytes[idx] = 0; }
    e.bucket_bytes[idx] += bytes;
}

uint32_t SizePolicy::link_bytes_used(const uint8_t link_id[RNS_ADDR_LEN], uint32_t now_ms) {
    LinkEntry* e = find_link(link_id);
    return e ? link_used(*e, now_ms) : 0;
}

void SizePolicy::register_request(const uint8_t* data, size_t len) {
    uint8_t id[RNS_ADDR_LEN];
    if (link_id_of_request(data, len, _sha, id)) add_link(id);
}

// ── per-destination limiter ─────────────────────────────────────────────────

bool SizePolicy::dest_gate(std::vector<DestEntry>& table, const uint8_t* dest,
                           uint32_t now_ms, uint32_t interval_ms) {
    for (auto& e : table) {
        if (std::memcmp(e.dest, dest, RNS_ADDR_LEN) != 0) continue;
        if (interval_ms != 0 && (uint32_t)(now_ms - e.last_ms) < interval_ms) return false;
        e.last_ms = now_ms;
        return true;
    }
    if (table.size() >= MAX_DESTS) {
        size_t oldest = 0;
        for (size_t i = 1; i < table.size(); ++i)
            if ((uint32_t)(now_ms - table[i].last_ms) > (uint32_t)(now_ms - table[oldest].last_ms))
                oldest = i;
        table.erase(table.begin() + (long)oldest);
    }
    DestEntry e;
    std::memcpy(e.dest, dest, RNS_ADDR_LEN);
    e.last_ms = now_ms;
    table.push_back(e);
    return true;
}

// Token bucket per queried destination: path_req_burst tokens, one back per
// path_req_per_dest_ms.
bool SizePolicy::path_req_gate(const uint8_t* target, uint32_t now_ms) {
    const uint8_t cap = _cfg.path_req_burst ? _cfg.path_req_burst : 1;
    const uint32_t interval = _cfg.path_req_per_dest_ms;
    if (interval == 0) return true;

    BucketEntry* e = nullptr;
    for (auto& b : _path_req_dests)
        if (std::memcmp(b.dest, target, RNS_ADDR_LEN) == 0) { e = &b; break; }
    if (e == nullptr) {
        if (_path_req_dests.size() >= MAX_DESTS) {
            size_t oldest = 0;
            for (size_t i = 1; i < _path_req_dests.size(); ++i)
                if ((uint32_t)(now_ms - _path_req_dests[i].used_ms) >
                    (uint32_t)(now_ms - _path_req_dests[oldest].used_ms)) oldest = i;
            _path_req_dests.erase(_path_req_dests.begin() + (long)oldest);
        }
        BucketEntry n;
        std::memcpy(n.dest, target, RNS_ADDR_LEN);
        n.tokens = cap;
        n.refill_ms = now_ms;
        n.used_ms = now_ms;
        _path_req_dests.push_back(n);
        e = &_path_req_dests.back();
    }

    const uint32_t gained = (uint32_t)(now_ms - e->refill_ms) / interval;
    if (gained > 0) {
        if (gained >= cap || e->tokens + gained >= cap) { e->tokens = cap; e->refill_ms = now_ms; }
        else { e->tokens = (uint8_t)(e->tokens + gained); e->refill_ms += gained * interval; }
    }
    if (e->tokens == 0) return false;
    if (e->tokens == cap) e->refill_ms = now_ms;     // the refill clock starts when the bucket leaves full
    e->tokens--;
    e->used_ms = now_ms;
    return true;
}

// ── the gates ───────────────────────────────────────────────────────────────

SizePolicy::Decision SizePolicy::check_outgoing(const uint8_t* data, size_t len,
                                                uint32_t now_ms) {
    Parsed p;
    Reason pre = precheck(data, len, p);
    if (pre != WHY_OK) return drop(pre);

    if (p.ptype == RNS_PTYPE_ANNOUNCE) {
        if (_cfg.rate_limits_off) return allow();

        // Answering a path request just heard for this destination: allowed
        // once per request, and not counted against the hourly cap.
        for (size_t i = 0; i < _path_resp_pending.size(); ++i) {
            if (std::memcmp(_path_resp_pending[i].dest, p.dest, RNS_ADDR_LEN) != 0) continue;
            const bool fresh = _cfg.path_response_bypass_ms != 0 &&
                (uint32_t)(now_ms - _path_resp_pending[i].last_ms) < _cfg.path_response_bypass_ms;
            _path_resp_pending.erase(_path_resp_pending.begin() + (long)i);
            if (fresh) {
                dest_gate(_announce_dests, p.dest, now_ms, 0);   // restart the destination's interval
                _path_responses++;
                return allow();
            }
            break;
        }

        // Forget announces older than an hour.
        size_t keep = 0;
        for (size_t i = 0; i < _announce_times.size(); ++i)
            if ((uint32_t)(now_ms - _announce_times[i]) < HOUR_MS)
                _announce_times[keep++] = _announce_times[i];
        _announce_times.resize(keep);

        if (_cfg.announce_per_hour != 0 && _announce_times.size() >= _cfg.announce_per_hour)
            return drop(WHY_ANNOUNCE_HOUR);
        if (!dest_gate(_announce_dests, p.dest, now_ms, _cfg.announce_per_dest_ms))
            return drop(WHY_ANNOUNCE_DEST);
        _announce_times.push_back(now_ms);
        return allow();
    }

    if (p.ptype == RNS_PTYPE_LINK_REQ) {
        uint8_t id[RNS_ADDR_LEN];
        if (link_id_of_request(data, len, _sha, id))
            link_charge(*add_link(id), now_ms, (uint32_t)len);
        return allow();
    }

    // A resource proof travels as a PROOF packet on the link; block it with
    // the rest of the resource contexts.
    if (p.dtype == RNS_DTYPE_LINK && is_resource_context(p.context)) return drop(WHY_RESOURCE);

    if (p.ptype == RNS_PTYPE_PROOF) return allow();   // small, only answers something received

    // DATA from here on.
    if (p.dtype == RNS_DTYPE_PLAIN) {
        uint8_t target[RNS_ADDR_LEN];
        if (!_cfg.rate_limits_off &&
            extract_path_request_target(data, len, target) &&
            !path_req_gate(target, now_ms))
            return drop(WHY_PATH_REQ);
        return allow();
    }

    if (p.dtype == RNS_DTYPE_LINK) {
        // An unknown link id still gets a budget: the device may have
        // restarted while the app kept a link open.
        LinkEntry* e = add_link(p.dest);
        if (!is_budget_exempt(p.context) && _cfg.link_budget_bytes != 0 &&
            link_used(*e, now_ms) + (uint32_t)len > _cfg.link_budget_bytes)
            return drop(WHY_LINK_BUDGET);
        link_charge(*e, now_ms, (uint32_t)len);
        return allow();
    }

    if (p.dtype == RNS_DTYPE_GROUP) return drop(WHY_GROUP);

    return allow();   // DATA to a SINGLE destination: an opportunistic message
}

SizePolicy::Decision SizePolicy::check_incoming(const uint8_t* data, size_t len,
                                                uint32_t now_ms) {
    Parsed p;
    Reason pre = precheck(data, len, p);
    if (pre != WHY_OK) return drop(pre);

    // A peer opening a link to the app: learn the link id so the app's
    // replies are counted against that link's budget.
    if (p.ptype == RNS_PTYPE_LINK_REQ) { register_request(data, len); return allow(); }

    // A path request from the mesh: remember what it asks for, so the app's
    // answer (an announce) is recognised on its way out.
    if (p.ptype == RNS_PTYPE_DATA && p.dtype == RNS_DTYPE_PLAIN) {
        uint8_t target[RNS_ADDR_LEN];
        if (extract_path_request_target(data, len, target))
            dest_gate(_path_resp_pending, target, now_ms, 0);
        return allow();
    }

    // Do not show the app a resource it cannot answer: its part requests
    // would be dropped on the way out anyway.
    if (p.dtype == RNS_DTYPE_LINK && is_resource_context(p.context) &&
        (p.ptype == RNS_PTYPE_DATA || p.ptype == RNS_PTYPE_PROOF))
        return drop(WHY_RESOURCE);

    return allow();
}

} // namespace MeshCoreRNode
