#!/usr/bin/env python3
"""End-to-end host test: two real Reticulum instances through two MeshCore RNodes.

    Reticulum A -- RNode protocol -- device A == simulated mesh == device B -- RNode protocol -- Reticulum B

Each device is the real pipeline (RNodeKiss, SizePolicy, TunnelEngine) running
in test/host/rnode_pair_sim. The mesh between them is simulated: no radio, no
loss, shortened fragment pacing. This shows that real Reticulum traffic passes
and that the size policy holds. It does NOT show timing over real LoRa.

Usage: rnode_pair_test.py <path to rnode_pair_sim binary>
Needs: pip install rns
"""
import json
import os
import pty
import subprocess
import sys
import tempfile
import time
import tty

APP = "mcrnode"
ASPECT = "pairtest"


def write_config(port):
    d = tempfile.mkdtemp(prefix="rnode_pair_")
    with open(os.path.join(d, "config"), "w") as f:
        f.write("[reticulum]\nenable_transport = No\nshare_instance = No\n\n"
                "[interfaces]\n  [[MeshCore RNode]]\n    type = RNodeInterface\n    enabled = yes\n"
                "    port = %s\n    frequency = 910525000\n    bandwidth = 62500\n"
                "    txpower = 22\n    spreadingfactor = 7\n    codingrate = 5\n" % port)
    return d


def emit(**kw):
    print(json.dumps(kw), flush=True)


def wait_for(cond, timeout):
    end = time.time() + timeout
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.05)
    return False


def responder(port):
    import RNS
    RNS.Reticulum(configdir=write_config(port), loglevel=RNS.LOG_WARNING)
    identity = RNS.Identity()
    dest = RNS.Destination(identity, RNS.Destination.IN, RNS.Destination.SINGLE, APP, ASPECT)
    dest.set_proof_strategy(RNS.Destination.PROVE_ALL)
    state = {"resources": 0}

    def on_packet(data, packet):
        emit(event="opportunistic_received", size=len(data))

    def on_link(link):
        def on_link_packet(data, packet):
            RNS.Packet(link, b"echo:" + data).send()
        def on_resource(resource):
            state["resources"] += 1
            emit(event="resource_received", size=resource.total_size)
        link.set_packet_callback(on_link_packet)
        link.set_resource_strategy(RNS.Link.ACCEPT_ALL)   # would accept, if one ever arrived
        link.set_resource_concluded_callback(on_resource)
        emit(event="link_accepted")

    dest.set_packet_callback(on_packet)
    dest.set_link_established_callback(on_link)
    emit(event="ready", dest=dest.hash.hex())
    while True:
        time.sleep(1)


def initiator(port, dest_hex):
    import RNS
    RNS.Reticulum(configdir=write_config(port), loglevel=RNS.LOG_WARNING)
    dest_hash = bytes.fromhex(dest_hex)
    time.sleep(1.0)

    # 1. Find the destination: a path request out, an announce back.
    t0 = time.time()
    RNS.Transport.request_path(dest_hash)
    found = wait_for(lambda: RNS.Transport.has_path(dest_hash), 60)
    emit(step="path", ok=found, seconds=round(time.time() - t0, 1))
    if not found:
        return
    identity = RNS.Identity.recall(dest_hash)
    dest = RNS.Destination(identity, RNS.Destination.OUT, RNS.Destination.SINGLE, APP, ASPECT)

    # 2. One opportunistic packet, the size of a full no-link LXMF message.
    proved = {"ok": False}
    t0 = time.time()
    receipt = RNS.Packet(dest, os.urandom(RNS.Packet.ENCRYPTED_MDU)).send()
    receipt.set_timeout(60)
    receipt.set_delivery_callback(lambda r: proved.update(ok=True))
    wait_for(lambda: proved["ok"], 60)
    emit(step="opportunistic", ok=proved["ok"], seconds=round(time.time() - t0, 1),
         bytes=RNS.Packet.ENCRYPTED_MDU)

    # 3. A link.
    up = {"ok": False}
    t0 = time.time()
    link = RNS.Link(dest)
    link.set_link_established_callback(lambda l: up.update(ok=True))
    wait_for(lambda: up["ok"] or link.status == RNS.Link.CLOSED, 90)
    emit(step="link", ok=up["ok"], seconds=round(time.time() - t0, 1),
         app_timeout=round(link.establishment_timeout, 1))
    if not up["ok"]:
        return

    # 4. One link packet, the size of a full single-packet LXMF message, echoed back.
    echoed = {"data": None}
    link.set_packet_callback(lambda data, packet: echoed.update(data=data))
    payload = os.urandom(RNS.Link.MDU - 5)       # the echo adds 5 bytes and must fit too
    t0 = time.time()
    RNS.Packet(link, payload).send()
    wait_for(lambda: echoed["data"] is not None, 60)
    emit(step="link_packet", ok=(echoed["data"] == b"echo:" + payload),
         seconds=round(time.time() - t0, 1), bytes=len(payload))

    # 5. A resource. The policy must stop it.
    done = {"status": None}
    t0 = time.time()
    resource = RNS.Resource(os.urandom(3000), link, callback=lambda r: done.update(status=r.status))
    wait_for(lambda: done["status"] is not None, 120)
    emit(step="resource_blocked", ok=(done["status"] is not None and done["status"] != RNS.Resource.COMPLETE),
         status=str(done["status"]), seconds=round(time.time() - t0, 1))

    # 6. The link still works afterwards.
    echoed["data"] = None
    if link.status == RNS.Link.ACTIVE:
        RNS.Packet(link, b"still here").send()
        wait_for(lambda: echoed["data"] is not None, 30)
    emit(step="link_survives", ok=(echoed["data"] == b"echo:still here"))
    link.teardown()
    time.sleep(1.5)


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "--responder":
        return responder(sys.argv[2])
    if len(sys.argv) >= 4 and sys.argv[1] == "--initiator":
        return initiator(sys.argv[2], sys.argv[3])

    sim_bin = sys.argv[1]
    ma, sa = pty.openpty()
    mb, sb = pty.openpty()
    for fd in (ma, sa, mb, sb):
        tty.setraw(fd)
    sim_log = tempfile.TemporaryFile()
    sim = subprocess.Popen([sim_bin, str(ma), str(mb)], pass_fds=(ma, mb), stderr=sim_log)

    me = [sys.executable, os.path.abspath(__file__)]
    resp = subprocess.Popen(me + ["--responder", os.ttyname(sa)], stdout=subprocess.PIPE, text=True)
    ready = json.loads(resp.stdout.readline())
    print("responder up, destination", ready["dest"])

    init = subprocess.Popen(me + ["--initiator", os.ttyname(sb), ready["dest"]],
                            stdout=subprocess.PIPE, text=True)
    results = {}
    for line in init.stdout:
        r = json.loads(line)
        results[r["step"]] = r
        extra = ", ".join("%s=%s" % (k, v) for k, v in r.items() if k not in ("step", "ok"))
        print(("ok   " if r["ok"] else "FAIL ") + r["step"] + (" (" + extra + ")" if extra else ""))
    init.wait()
    resp.terminate()
    resp_out = resp.stdout.read()
    sim.terminate()
    sim.wait(timeout=5)
    sim_log.seek(0)
    log = sim_log.read().decode(errors="replace")

    print("--- device log ---")
    print(log.rstrip())

    wanted = ["path", "opportunistic", "link", "link_packet", "resource_blocked", "link_survives"]
    failures = [s for s in wanted if not results.get(s, {}).get("ok")]
    if "resource_received" in resp_out:
        failures.append("a resource reached the responder")
    if "DROP (resource transfer)" not in log:
        failures.append("the device log shows no resource drop")
    if failures:
        print("rnode_pair_test: FAILED: " + "; ".join(failures))
        return 1
    print("rnode_pair_test: real Reticulum traffic passed through two devices; the resource was blocked")
    return 0


if __name__ == "__main__":
    sys.exit(main())
