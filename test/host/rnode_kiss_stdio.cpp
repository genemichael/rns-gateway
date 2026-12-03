/*
 * Host stand-in for a MeshCore RNode, for the acceptance test against the
 * real Python Reticulum RNode driver (test/host/rnode_accept_test.py).
 *
 * Bytes from the app arrive on stdin, bytes to the app leave on stdout.
 * There is no radio: every packet the size policy allows is handed straight
 * back to the app as if it had been heard on the mesh (a loopback).
 * Each decision is logged on stderr.
 */
#include <cstdio>
#include <unistd.h>
#include <vector>

#include "RNodeKiss.h"
#include "SizePolicy.h"
#include "sha256_host.h"

using namespace MeshCoreRNode;

int main() {
    RNodeKiss kiss;
    SizePolicy policy(sha256_host::sha256, SizePolicy::Config());

    uint8_t buf[512];
    for (;;) {
        ssize_t n = read(0, buf, sizeof(buf));
        if (n <= 0) break;

        std::vector<uint8_t> replies;
        std::vector<std::vector<uint8_t>> packets;
        kiss.feed(buf, (size_t)n, replies, packets);

        for (const auto& p : packets) {
            SizePolicy::Decision d = policy.check_outgoing(p.data(), p.size(), 0);
            std::fprintf(stderr, "packet %u bytes: %s (%s)\n", (unsigned)p.size(),
                         d.verdict == SizePolicy::ALLOW ? "ALLOW" : "DROP",
                         SizePolicy::reason_text(d.reason));
            if (d.verdict == SizePolicy::ALLOW)
                RNodeKiss::frame_data(p.data(), p.size(), replies);
        }

        size_t off = 0;
        while (off < replies.size()) {
            ssize_t w = write(1, replies.data() + off, replies.size() - off);
            if (w <= 0) return 1;
            off += (size_t)w;
        }
    }
    return 0;
}
