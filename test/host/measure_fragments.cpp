// Host measurement: how many tunnel fragments one Reticulum packet becomes.
//
// Uses the gateway's real codec (MeshCoreTunnelCodec) to build every fragment,
// then decodes and reassembles them to prove the round trip.
// Airtime figures are CALCULATED from the LoRa formula, not measured on radio.
//
// Build and run: scripts/measure_fragments.sh
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "MeshCoreTunnelCodec.h"

using namespace MeshCoreTunnel;

// MeshCore limits, read from src/MeshCore.h and src/helpers/BaseChatMesh.h.
static const int MAX_TEXT_LEN = 160;   // "<name>: " + text must fit in this
static const int CIPHER_BLOCK = 16;

// LoRa time on air in ms. Semtech formula, explicit header, CRC on.
static double lora_airtime_ms(int payload_bytes, int sf, double bw_khz, int cr_denom,
                              int preamble_syms) {
    double tsym = std::pow(2.0, sf) / bw_khz;            // ms
    int de = (tsym > 16.0) ? 1 : 0;
    double num = 8.0 * payload_bytes - 4.0 * sf + 28 + 16;
    double n = std::ceil(num / (4.0 * (sf - 2 * de))) * cr_denom;
    if (n < 0) n = 0;
    return (preamble_syms + 4.25) * tsym + (8 + n) * tsym;
}

// Bytes on air for one channel fragment, zero hop.
// header 1 + path_len 1 + channel hash 1 + MAC 2 + AES blocks of
// (timestamp 4 + type 1 + "<name>: " + text). Read from Mesh::createGroupDatagram
// and BaseChatMesh::sendGroupMessage.
static int on_air_bytes(int name_len, int text_len, int hops) {
    int plain = 5 + name_len + 2 + text_len;
    int cipher = ((plain + CIPHER_BLOCK - 1) / CIPHER_BLOCK) * CIPHER_BLOCK;
    return 1 + 1 + hops + 1 + 2 + cipher;
}

int main(int argc, char** argv) {
    int name_len = (argc > 1) ? atoi(argv[1]) : 12;      // node name length, an assumption
    const int sf = 7, cr = 5, preamble = 16;             // gateway build flags
    const double bw = 62.5;
    const int sizes[] = {100, 300, 500};
    const int payloads[] = {64, 96};

    printf("node name length assumed: %d chars\n", name_len);
    printf("radio for airtime calc: SF%d BW%.1f kHz CR4/%d preamble %d\n\n", sf, bw, cr, preamble);

    for (int ps : payloads) {
        // Largest text one fragment produces at this payload size.
        int full_text = 4 + (int)b64url_encode(std::vector<uint8_t>(6 + ps).data(), 6 + ps).size();
        bool fits = (name_len + 2 + full_text) <= MAX_TEXT_LEN;
        printf("payload_size=%d: full fragment text=%d chars, with name prefix=%d, limit=%d -> %s\n",
               ps, full_text, name_len + 2 + full_text, MAX_TEXT_LEN,
               fits ? "fits" : "DOES NOT FIT (MeshCore would truncate)");
        if (!fits) { printf("\n"); continue; }

        printf("%8s %6s %10s %12s %14s %16s %16s\n", "pkt", "frags", "text_chars",
               "air_bytes", "airtime_ms", "zero_hop_total_s", "flood_total_s");
        for (int len : sizes) {
            std::vector<uint8_t> pkt(len);
            for (int i = 0; i < len; ++i) pkt[i] = (uint8_t)(i * 7 + 3);

            uint8_t total = fragment_count(len, (uint16_t)ps);
            std::vector<uint8_t> rebuilt;
            int chars = 0, air = 0;
            double air_ms = 0, flood_s = 0;
            for (uint8_t idx = 0; idx < total; ++idx) {
                size_t off = (size_t)idx * ps;
                size_t chunk = ((size_t)len - off < (size_t)ps) ? (size_t)len - off : (size_t)ps;
                std::string wire = encode_channel_fragment(idx, 0x01020304u, total,
                                                           pkt.data() + off, chunk);
                FragHeader h;
                std::vector<uint8_t> out;
                if (!decode_channel_fragment(wire, h, out) || h.frag_idx != idx) {
                    printf("ROUND TRIP FAILED\n");
                    return 1;
                }
                rebuilt.insert(rebuilt.end(), out.begin(), out.end());
                chars += (int)wire.size();
                int b = on_air_bytes(name_len, (int)wire.size(), 0);
                double ms = lora_airtime_ms(b, sf, bw, cr, preamble);
                air += b;
                air_ms += ms;
                // Flood mode gap: 12 airtimes after each fragment but the last.
                if (idx + 1 < total) flood_s += 12.0 * ms / 1000.0;
            }
            if (rebuilt != pkt) { printf("REASSEMBLY MISMATCH\n"); return 1; }
            // Zero hop: gateway waits 2500 ms between channel fragments.
            double zero_s = (total - 1) * 2.5 + air_ms / 1000.0;
            flood_s += air_ms / 1000.0;
            printf("%8d %6u %10d %12d %14.0f %16.1f %16.1f\n", len, (unsigned)total, chars,
                   air, air_ms, zero_s, flood_s);
        }
        printf("\n");
    }
    printf("frags and text_chars: produced by the real codec and round-tripped.\n");
    printf("air_bytes, airtime, totals: calculated. NOT_EXECUTED on radio.\n");
    return 0;
}
