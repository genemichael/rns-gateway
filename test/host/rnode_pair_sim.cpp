/*
 * Two MeshCore RNodes and the mesh between them, on a host.
 *
 * Each simulated device is the real pipeline: RNodeKiss -> SizePolicy ->
 * TunnelEngine. The "mesh" is this program: a channel text sent by one device
 * is handed to the other as "<name>: <text>", a direct text is handed over
 * with the sender's key and acknowledged. No radio, no loss, no repeaters.
 *
 * Used by test/host/rnode_pair_test.py, which attaches a real Python
 * Reticulum instance to each device.
 *
 * Usage: rnode_pair_sim <fd of app A> <fd of app B>
 * Fragment pacing is shortened (see make_engine_cfg) so the test runs in
 * seconds. Timing over real LoRa is NOT what this measures.
 */
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <poll.h>
#include <signal.h>
#include <string>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "RNodeKiss.h"
#include "SizePolicy.h"
#include "TunnelEngine.h"
#include "sha256_host.h"

using namespace MeshCoreRNode;

static uint32_t millis() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000ULL);
}

static volatile sig_atomic_t g_stop = 0;
static void on_term(int) { g_stop = 1; }

static const uint32_t MESH_LATENCY_MS = 150;   // one fragment "on air"

struct Device;

struct Delivery {
    uint32_t    at_ms;
    bool        direct;
    std::string text;
};

struct SimLink : public TunnelLink {
    Device* self = nullptr;
    Device* peer = nullptr;
    bool sendChannelText(const char* text, uint32_t) override;
    bool sendDirectText(const uint8_t* pk, const char* text, uint32_t) override;
    bool ensureContact(const uint8_t*, const char*) override { return true; }
    const char* selfPubKeyHex() override;
    uint32_t nowEpoch() override { return 0; }
    uint32_t channelFragAirtimeMs(size_t) override { return 0; }
};

static TunnelEngine::Config make_engine_cfg(uint32_t seed) {
    TunnelEngine::Config c;
    c.fragment_delay_ms = 300;          // real default: 2500
    c.direct_frag_delay_ms = 100;       // real default: 500
    c.direct_ack_timeout_ms = 2000;     // real default: 4000
    c.seed = seed;
    return c;
}

struct Device {
    std::string name, key_hex;
    uint8_t     key[32];
    int         fd;
    SimLink     link;
    RNodeKiss   kiss;
    SizePolicy  policy;
    TunnelEngine engine;
    std::deque<Delivery> inbox;
    std::deque<uint32_t> acks;

    Device(const char* n, uint8_t key_seed, int fd_)
        : name(n), fd(fd_), policy(sha256_host::sha256, SizePolicy::Config()),
          engine(link, sha256_host::sha256, make_engine_cfg(0xA5A50000u + key_seed)) {
        static const char* h = "0123456789abcdef";
        for (int i = 0; i < 32; ++i) {
            key[i] = (uint8_t)(key_seed + i);
            key_hex += h[key[i] >> 4];
            key_hex += h[key[i] & 15];
        }
    }

    void write_app(const std::vector<uint8_t>& b) {
        size_t off = 0;
        while (off < b.size()) {
            ssize_t w = write(fd, b.data() + off, b.size() - off);
            if (w <= 0) return;
            off += (size_t)w;
        }
    }

    void from_app(const uint8_t* buf, size_t n, uint32_t now) {
        std::vector<uint8_t> replies;
        std::vector<std::vector<uint8_t>> packets;
        kiss.feed(buf, n, replies, packets);
        if (!replies.empty()) write_app(replies);
        for (const auto& p : packets) {
            SizePolicy::Decision d = policy.check_outgoing(p.data(), p.size(), now);
            if (d.verdict == SizePolicy::DROP) {
                std::fprintf(stderr, "[%s] app->mesh %s %u bytes ctx=%02x DROP (%s)\n", name.c_str(),
                             MeshCoreTunnel::packet_kind(p[0]), (unsigned)p.size(),
                             p.size() > 18 ? p[18] : 0, SizePolicy::reason_text(d.reason));
                continue;
            }
            TunnelEngine::SendResult r = engine.send_packet(p.data(), p.size(), now);
            std::fprintf(stderr, "[%s] app->mesh %s %u bytes ctx=%02x %s\n", name.c_str(),
                         MeshCoreTunnel::packet_kind(p[0]), (unsigned)p.size(),
                         p.size() > 18 ? p[18] : 0, r == TunnelEngine::SEND_QUEUED ? "queued" : "REFUSED");
        }
    }

    void step(uint32_t now) {
        while (!inbox.empty() && (int32_t)(now - inbox.front().at_ms) >= 0) {
            Delivery d = inbox.front();
            inbox.pop_front();
            if (d.direct) engine.on_contact_text(link.peer->key, d.text.c_str(), now);
            else          engine.on_channel_text(d.text.c_str(), now);
        }
        while (!acks.empty() && (int32_t)(now - acks.front()) >= 0) {
            acks.pop_front();
            engine.on_direct_ack();
        }
        engine.loop(now);

        std::vector<uint8_t> p;
        while (engine.pop_received(p)) {
            SizePolicy::Decision d = policy.check_incoming(p.data(), p.size(), now);
            std::fprintf(stderr, "[%s] mesh->app %s %u bytes %s\n", name.c_str(),
                         MeshCoreTunnel::packet_kind(p[0]), (unsigned)p.size(),
                         d.verdict == SizePolicy::ALLOW ? "delivered" : "WITHHELD");
            if (d.verdict != SizePolicy::ALLOW) continue;
            if (!kiss.radio_on()) continue;       // no app attached
            std::vector<uint8_t> framed;
            RNodeKiss::frame_data(p.data(), p.size(), framed);
            write_app(framed);
        }
    }
};

bool SimLink::sendChannelText(const char* text, uint32_t) {
    peer->inbox.push_back(Delivery{millis() + MESH_LATENCY_MS, false, self->name + ": " + text});
    return true;
}
bool SimLink::sendDirectText(const uint8_t* pk, const char* text, uint32_t) {
    for (int i = 0; i < 32; ++i) if (pk[i] != peer->key[i]) return false;   // unknown contact
    peer->inbox.push_back(Delivery{millis() + MESH_LATENCY_MS, true, text});
    self->acks.push_back(millis() + 2 * MESH_LATENCY_MS);
    return true;
}
const char* SimLink::selfPubKeyHex() { return self->key_hex.c_str(); }

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: %s <fdA> <fdB>\n", argv[0]); return 2; }
    Device a("NodeA", 0x01, atoi(argv[1]));
    Device b("NodeB", 0x81, atoi(argv[2]));
    a.link.self = &a; a.link.peer = &b;
    b.link.self = &b; b.link.peer = &a;
    a.engine.start(millis());
    b.engine.start(millis());

    struct pollfd fds[2] = {{a.fd, POLLIN, 0}, {b.fd, POLLIN, 0}};
    Device* devs[2] = {&a, &b};
    uint8_t buf[1024];
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    while (!g_stop) {
        int rc = poll(fds, 2, 10);
        if (rc < 0) continue;
        uint32_t now = millis();
        for (int i = 0; i < 2; ++i) {
            if (fds[i].revents & POLLIN) {
                ssize_t n = read(fds[i].fd, buf, sizeof(buf));
                if (n > 0) devs[i]->from_app(buf, (size_t)n, now);
            }
            if (fds[i].revents & (POLLHUP | POLLERR | POLLNVAL)) fds[i].fd = -1;
        }
        if (fds[0].fd < 0 && fds[1].fd < 0) break;
        a.step(now);
        b.step(now);
    }
    std::fprintf(stderr,
                 "summary A: tx=%u rx=%u direct=%u fallback=%u peers=%u routes=%u drops=%u\n"
                 "summary B: tx=%u rx=%u direct=%u fallback=%u peers=%u routes=%u drops=%u\n",
                 a.engine.tx_packets(), a.engine.rx_packets(), a.engine.direct_tx(),
                 a.engine.direct_fallbacks(), (unsigned)a.engine.peer_count(),
                 (unsigned)a.engine.route_count(), a.policy.dropped_total(),
                 b.engine.tx_packets(), b.engine.rx_packets(), b.engine.direct_tx(),
                 b.engine.direct_fallbacks(), (unsigned)b.engine.peer_count(),
                 (unsigned)b.engine.route_count(), b.policy.dropped_total());
    return 0;
}
