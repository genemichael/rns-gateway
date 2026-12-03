/*
 * Host tests for RNodeKiss, the RNode command layer of the MeshCore RNode.
 * Run: ./scripts/run_rnode_host_tests.sh
 *
 * The connect sequences below are the bytes Python Reticulum sends
 * (RNS/Interfaces/RNodeInterface.py: detect(), initRadio(), detach).
 */
#include "RNodeKiss.h"

#include <cstdio>
#include <cstring>
#include <vector>

using namespace MeshCoreRNode;
using namespace MeshCoreRNode::Kiss;

static int g_fail = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__);\
            ++g_fail;                                                           \
        }                                                                       \
    } while (0)

typedef std::vector<uint8_t> Bytes;
typedef std::vector<Bytes> Packets;

// KISS.escape() from RNodeInterface.py.
static Bytes py_escape(const Bytes& in) {
    Bytes out;
    for (uint8_t b : in) {
        if (b == 0xDB)      { out.push_back(0xDB); out.push_back(0xDD); }
        else if (b == 0xC0) { out.push_back(0xDB); out.push_back(0xDC); }
        else                out.push_back(b);
    }
    return out;
}
static Bytes py_cmd(uint8_t cmd, const Bytes& data) {
    Bytes f{0xC0, cmd};
    Bytes e = py_escape(data);
    f.insert(f.end(), e.begin(), e.end());
    f.push_back(0xC0);
    return f;
}
static Bytes be32(uint32_t v) {
    return Bytes{(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
}
static void append(Bytes& a, const Bytes& b) { a.insert(a.end(), b.begin(), b.end()); }

static Bytes run(RNodeKiss& k, const Bytes& in, Packets* pk = nullptr) {
    Bytes replies;
    Packets local;
    k.feed(in.data(), in.size(), replies, pk ? *pk : local);
    return replies;
}

// Split a reply stream into (command, unescaped payload) frames.
struct Frame { uint8_t cmd; Bytes payload; };
static std::vector<Frame> split(const Bytes& s) {
    std::vector<Frame> out;
    bool in = false, have = false, esc = false;
    Frame cur{0, {}};
    for (uint8_t b : s) {
        if (b == 0xC0) {
            if (in && have) out.push_back(cur);
            in = true; have = false; esc = false; cur = Frame{0, {}};
            continue;
        }
        if (!in) continue;
        if (!have) { cur.cmd = b; have = true; continue; }
        if (b == 0xDB) { esc = true; continue; }
        if (esc) { b = (b == 0xDC) ? 0xC0 : (b == 0xDD ? 0xDB : b); esc = false; }
        cur.payload.push_back(b);
    }
    return out;
}

static void test_python_detect() {
    RNodeKiss k;
    // detect(): one write, FENDs shared between frames.
    const Bytes detect{0xC0, 0x08, 0x73, 0xC0, 0x50, 0x00, 0xC0, 0x48, 0x00, 0xC0, 0x49, 0x00, 0xC0};
    Bytes r = run(k, detect);
    const Bytes want{0xC0, 0x08, 0x46, 0xC0,          // DETECT_RESP
                     0xC0, 0x50, 0x01, 0x34, 0xC0,    // firmware 1.52
                     0xC0, 0x48, 0x80, 0xC0,          // PLATFORM_ESP32
                     0xC0, 0x49, 0x81, 0xC0};         // MCU_ESP32
    CHECK(r == want, "detect replies byte-exact");
    CHECK(k.detected(), "detected flag set");
}

static void test_nrf52_identity() {
    RNodeKiss::Identity id;
    id.platform = PLATFORM_NRF52;
    id.mcu = MCU_NRF52;
    RNodeKiss k(id);
    std::vector<Frame> f = split(run(k, Bytes{0xC0, 0x48, 0x00, 0xC0, 0x49, 0x00, 0xC0}));
    CHECK(f.size() == 2 && f[0].payload == Bytes{0x70} && f[1].payload == Bytes{0x71},
          "nRF52 platform and MCU bytes");
}

static void test_python_init_radio() {
    RNodeKiss k;
    const uint32_t freq = 0x33C0DB10;   // contains FEND and FESC bytes: exercises escaping
    const uint32_t bw = 62500;
    Bytes in;
    append(in, py_cmd(CMD_FREQUENCY, be32(freq)));
    append(in, py_cmd(CMD_BANDWIDTH, be32(bw)));
    append(in, py_cmd(CMD_TXPOWER, Bytes{22}));
    append(in, py_cmd(CMD_SF, Bytes{7}));
    append(in, py_cmd(CMD_CR, Bytes{5}));
    append(in, py_cmd(CMD_ST_ALOCK, Bytes{0x03, 0xE8}));
    append(in, py_cmd(CMD_LT_ALOCK, Bytes{0x00, 0x64}));
    append(in, py_cmd(CMD_RADIO_STATE, Bytes{0x01}));

    Bytes r = run(k, in);
    // The device must echo every value exactly: validateRadioState() compares.
    Bytes want;
    append(want, py_cmd(CMD_FREQUENCY, be32(freq)));
    append(want, py_cmd(CMD_BANDWIDTH, be32(bw)));
    append(want, py_cmd(CMD_TXPOWER, Bytes{22}));
    append(want, py_cmd(CMD_SF, Bytes{7}));
    append(want, py_cmd(CMD_CR, Bytes{5}));
    append(want, py_cmd(CMD_ST_ALOCK, Bytes{0x03, 0xE8}));
    append(want, py_cmd(CMD_LT_ALOCK, Bytes{0x00, 0x64}));
    append(want, py_cmd(CMD_RADIO_STATE, Bytes{0x01}));
    CHECK(r == want, "radio settings echoed byte-exact, escaped like Python");

    const RNodeKiss::HostRadio& h = k.host_radio();
    CHECK(h.frequency_hz == freq && h.bandwidth_hz == bw && h.tx_power == 22 && h.sf == 7 &&
          h.cr == 5 && h.radio_on, "host radio stored");
}

static void test_any_settings_accepted() {
    // The device does not judge the settings: whatever the app sets comes back.
    RNodeKiss k;
    const uint32_t freqs[] = {137000000u, 433050000u, 868000000u, 2400000000u};
    for (uint32_t f : freqs) {
        std::vector<Frame> fr = split(run(k, py_cmd(CMD_FREQUENCY, be32(f))));
        CHECK(fr.size() == 1 && fr[0].payload == be32(f), "frequency echoed");
    }
    for (uint8_t txp = 0; txp <= 37; ++txp) {
        std::vector<Frame> fr = split(run(k, py_cmd(CMD_TXPOWER, Bytes{txp})));
        CHECK(fr.size() == 1 && fr[0].payload == Bytes{txp}, "tx power echoed, not clamped");
    }
    for (uint8_t sf = 5; sf <= 12; ++sf) {
        std::vector<Frame> fr = split(run(k, py_cmd(CMD_SF, Bytes{sf})));
        CHECK(fr.size() == 1 && fr[0].payload == Bytes{sf}, "sf echoed");
    }
}

static void test_queries() {
    RNodeKiss k;
    run(k, py_cmd(CMD_FREQUENCY, be32(915000000u)));
    run(k, py_cmd(CMD_SF, Bytes{9}));
    std::vector<Frame> f = split(run(k, py_cmd(CMD_FREQUENCY, be32(0))));
    CHECK(f.size() == 1 && f[0].payload == be32(915000000u), "frequency 0 is a query");
    f = split(run(k, py_cmd(CMD_SF, Bytes{0xFF})));
    CHECK(f.size() == 1 && f[0].payload == Bytes{9}, "sf 0xFF is a query");
    f = split(run(k, py_cmd(CMD_RADIO_STATE, Bytes{0xFF})));
    CHECK(f.size() == 1 && f[0].payload == Bytes{0x00}, "radio state query, off");
    f = split(run(k, py_cmd(CMD_READY, Bytes{0x00})));
    CHECK(f.size() == 1 && f[0].cmd == CMD_READY && f[0].payload == Bytes{0x01}, "ready query");
}

static void test_ratspeak_startup() {
    // Ratspeak (reticulum-rs): capability preflight, then radio off, then on.
    RNodeKiss k;
    std::vector<Frame> f = split(run(k, py_cmd(CMD_ROM_READ, Bytes{0x00})));
    CHECK(f.size() == 1 && f[0].cmd == CMD_ROM_READ, "ROM_READ answered");
    CHECK(f[0].payload.size() >= RNODE_EEPROM_LOCK_AT + 1, "EEPROM image long enough");
    CHECK(f[0].payload[RNODE_EEPROM_LOCK_AT] != 0x73, "EEPROM info lock clear: unprovisioned");

    f = split(run(k, py_cmd(CMD_RADIO_STATE, Bytes{0x00})));
    CHECK(f.size() == 1 && f[0].payload == Bytes{0x00}, "radio off echoed");
    f = split(run(k, py_cmd(CMD_RADIO_STATE, Bytes{0x01})));
    CHECK(f.size() == 1 && f[0].payload == Bytes{0x01}, "radio on echoed");
}

static void test_data_round_trip() {
    RNodeKiss k;
    run(k, py_cmd(CMD_RADIO_STATE, Bytes{0x01}));

    Bytes pkt;
    for (int i = 0; i < 300; ++i) pkt.push_back((uint8_t)(i * 13));   // includes 0xC0 and 0xDB
    pkt[10] = 0xC0; pkt[11] = 0xDB; pkt[12] = 0xDC; pkt[13] = 0xDD;

    Packets got;
    Bytes r = run(k, py_cmd(CMD_DATA, pkt), &got);
    CHECK(r.empty(), "data frame produces no reply");
    CHECK(got.size() == 1 && got[0] == pkt, "packet from app unescaped intact");

    Bytes framed;
    RNodeKiss::frame_data(pkt.data(), pkt.size(), framed);
    CHECK(framed == py_cmd(CMD_DATA, pkt), "packet to app framed like Python expects");
}

static void test_chunking() {
    // BLE delivers 20-byte (or smaller) chunks; one byte at a time must work.
    RNodeKiss k;
    Bytes in;
    append(in, Bytes{0xC0, 0x08, 0x73, 0xC0});
    append(in, py_cmd(CMD_RADIO_STATE, Bytes{0x01}));
    Bytes pkt(100, 0xC0);
    append(in, py_cmd(CMD_DATA, pkt));

    Bytes replies;
    Packets got;
    for (uint8_t b : in) k.feed(&b, 1, replies, got);
    CHECK(split(replies).size() == 2, "two replies when fed byte by byte");
    CHECK(got.size() == 1 && got[0] == pkt, "packet intact when fed byte by byte");
}

static void test_data_gates() {
    RNodeKiss k;
    Packets got;
    Bytes pkt(50, 0x11);
    run(k, py_cmd(CMD_DATA, pkt), &got);
    CHECK(got.empty() && k.dropped_radio_off() == 1, "data refused while radio is off");

    run(k, py_cmd(CMD_RADIO_STATE, Bytes{0x01}));
    Bytes max(RNODE_HW_MTU, 0x22);
    run(k, py_cmd(CMD_DATA, max), &got);
    CHECK(got.size() == 1 && got[0].size() == RNODE_HW_MTU, "508 byte packet accepted");

    Bytes big(RNODE_HW_MTU + 1, 0x33);
    run(k, py_cmd(CMD_DATA, big), &got);
    CHECK(got.size() == 1 && k.dropped_oversize() == 1, "509 byte packet dropped whole");

    run(k, py_cmd(CMD_DATA, pkt), &got);
    CHECK(got.size() == 2 && got[1] == pkt, "parser recovers after an oversize frame");

    run(k, Bytes{0xC0, 0xC0, 0xC0, 0x00, 0xC0}, &got);
    CHECK(got.size() == 2, "empty frames deliver nothing");
}

static void test_ignored_and_malformed() {
    RNodeKiss k;
    // Things a setup tool or app may send that must never be acted on.
    Bytes in;
    append(in, py_cmd(0x52, Bytes{0x00, 0x03}));   // ROM_WRITE
    append(in, py_cmd(0x59, Bytes{0xF8}));         // UNLOCK_ROM
    append(in, py_cmd(0x55, Bytes{0xF8}));         // RESET
    append(in, py_cmd(0x61, Bytes{0x01}));         // FW_UPD
    append(in, py_cmd(0x46, Bytes{0x02}));         // BT_CTRL
    append(in, py_cmd(0x66, Bytes{0x01}));         // DISP_READ
    CHECK(run(k, in).empty(), "unsupported commands get no reply");
    CHECK(k.ignored_commands() == 6, "unsupported commands counted");

    // Wrong lengths are not echoed: a strict host treats a bad echo as fatal.
    CHECK(run(k, py_cmd(CMD_FREQUENCY, Bytes{0x01, 0x02, 0x03})).empty(), "short frequency ignored");
    CHECK(run(k, py_cmd(CMD_SF, Bytes{7, 7})).empty(), "long sf ignored");
    CHECK(run(k, py_cmd(CMD_DETECT, Bytes{0x00})).empty(), "wrong detect byte ignored");
    CHECK(k.malformed_commands() == 3 && !k.detected(), "malformed commands counted");
}

static void test_reset() {
    RNodeKiss k;
    run(k, Bytes{0xC0, 0x08, 0x73, 0xC0});
    run(k, py_cmd(CMD_RADIO_STATE, Bytes{0x01}));
    run(k, Bytes{0xC0, 0x00, 0x01, 0x02});          // half a data frame, then disconnect
    k.reset();
    CHECK(!k.detected() && !k.radio_on(), "reset clears host state");
    Packets got;
    run(k, Bytes{0x03, 0x04, 0xC0}, &got);
    CHECK(got.empty(), "reset discards a half-received frame");
}

int main() {
    test_python_detect();
    test_nrf52_identity();
    test_python_init_radio();
    test_any_settings_accepted();
    test_queries();
    test_ratspeak_startup();
    test_data_round_trip();
    test_chunking();
    test_data_gates();
    test_ignored_and_malformed();
    test_reset();
    if (g_fail) { std::fprintf(stderr, "test_rnode_kiss: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_rnode_kiss: all tests passed\n");
    return 0;
}
