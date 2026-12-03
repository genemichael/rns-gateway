#!/usr/bin/env python3
"""Acceptance test: does the real Python Reticulum RNode driver accept us?

Runs RNS.Interfaces.RNodeInterface (the code rnsd, NomadNet and MeshChat use,
and the base of the Sideband and Columba drivers) against the MeshCore RNode's
command layer over a virtual serial port. No radio, no Bluetooth: packets the
size policy allows are looped straight back.

Usage: rnode_accept_test.py <path to rnode_kiss_stdio binary>
Needs: pip install rns
"""
import os
import pty
import subprocess
import sys
import tempfile
import threading
import time
import tty

import RNS
from RNS.Interfaces.RNodeInterface import RNodeInterface

FREQ, BW, TXP, SF, CR = 910525000, 62500, 22, 7, 5


class Owner:
    """Stands in for RNS.Transport: collects what the interface receives."""

    def __init__(self):
        self.received = []

    def inbound(self, data, interface):
        self.received.append(bytes(data))


def bridge(src_fd, dst_fd):
    try:
        while True:
            data = os.read(src_fd, 4096)
            if not data:
                return
            os.write(dst_fd, data)
    except OSError:
        return


def packet(ptype, dtype, context, total, fill):
    flags = (ptype & 3) | ((dtype & 3) << 2)
    p = bytes([flags, 0]) + bytes(range(0x10, 0x20)) + bytes([context])
    return p + bytes([fill]) * (total - len(p))


def main():
    device_bin = sys.argv[1]
    master, slave = pty.openpty()
    tty.setraw(master)
    tty.setraw(slave)
    slave_path = os.ttyname(slave)

    dev = subprocess.Popen([device_bin], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, bufsize=0)
    threading.Thread(target=bridge, args=(master, dev.stdin.fileno()), daemon=True).start()
    threading.Thread(target=bridge, args=(dev.stdout.fileno(), master), daemon=True).start()

    # The driver needs a Reticulum instance to exist. Give it a private one
    # with no interfaces and no shared-instance sockets.
    configdir = tempfile.mkdtemp(prefix="rnode_accept_")
    with open(os.path.join(configdir, "config"), "w") as f:
        f.write("[reticulum]\nenable_transport = No\nshare_instance = No\n\n[interfaces]\n")
    RNS.Reticulum(configdir=configdir, loglevel=RNS.LOG_VERBOSE)
    owner = Owner()
    config = {"name": "MeshCore RNode host test", "port": slave_path,
              "frequency": FREQ, "bandwidth": BW, "txpower": TXP,
              "spreadingfactor": SF, "codingrate": CR}
    iface = RNodeInterface(owner, config)

    failures = []

    def check(cond, msg):
        print(("ok   " if cond else "FAIL ") + msg)
        if not cond:
            failures.append(msg)

    check(iface.detected, "driver detected the device")
    check(iface.firmware_ok, "driver accepted the firmware version %s.%s"
          % (iface.maj_version, iface.min_version))
    check(iface.online, "driver validated the radio settings and brought the interface online")
    check(iface.r_frequency == FREQ and iface.r_bandwidth == BW and iface.r_txpower == TXP
          and iface.r_sf == SF and iface.r_cr == CR, "driver read back the settings it set")
    check(iface.bitrate > 0, "driver computed a bitrate (%.0f bit/s)" % iface.bitrate)

    if iface.online:
        # Reticulum types: DATA=0, PROOF=3; SINGLE=0, LINK=3.
        opportunistic = packet(0, 0, 0x00, 300, 0xC0)        # full of FEND bytes on purpose
        link_message = packet(0, 3, 0x00, 450, 0xDB)         # full of FESC bytes on purpose
        resource_adv = packet(0, 3, 0x02, 200, 0x55)         # resource advertisement
        resource_part = packet(0, 3, 0x01, 480, 0x66)        # resource part
        for p in (opportunistic, link_message, resource_adv, resource_part):
            iface.process_outgoing(p)
            time.sleep(0.3)
        time.sleep(0.7)
        check(opportunistic in owner.received, "300 byte opportunistic packet came back intact")
        check(link_message in owner.received, "450 byte single-packet link message came back intact")
        check(resource_adv not in owner.received, "resource advertisement was dropped by the policy")
        check(resource_part not in owner.received, "resource part was dropped by the policy")
        check(len(owner.received) == 2, "exactly two packets were delivered to the driver")

    iface.detach()
    time.sleep(0.6)
    dev.stdin.close()
    try:
        dev.wait(timeout=2)
    except subprocess.TimeoutExpired:
        dev.kill()
    print("--- device log ---")
    print(dev.stderr.read().decode(errors="replace").rstrip())

    if failures:
        print("rnode_accept_test: %d failure(s)" % len(failures))
        return 1
    print("rnode_accept_test: Python Reticulum %s accepted the device" % RNS.__version__)
    return 0


if __name__ == "__main__":
    sys.exit(main())
