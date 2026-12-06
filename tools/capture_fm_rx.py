#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Capture 8 kHz signed-byte PCM from either serial FM receive profile."""

import argparse
import json
import struct
import time
from pathlib import Path

from rfoundry_debug import DebugLink, DebugLinkError

FM_STREAM = 0x25
OPEN_RX, STATUS, READ, STOP = 1, 3, 4, 6
OPEN_RX_BYPASS, BYPASS_INFO = 15, 16
AVAILABLE, ACTIVE, RESTORED = 1, 2, 4
REGISTER_NAMES = ("rf_saved", "rf_active", "rf_restored", "modem_saved", "modem_active", "modem_restored")


def request(link, op, *payload):
    return link.request(FM_STREAM, bytes((op, *payload)))[1]


def diagnostics(link):
    flags, *registers = struct.unpack("<BHHHIII", request(link, BYPASS_INFO))
    return dict(zip(REGISTER_NAMES, registers), flags=flags)


def wait_for(link, operation, state):
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        result = operation(link)
        if state(result):
            return result
        time.sleep(.025)
    raise DebugLinkError("FM sample stream did not reach the requested receive state")


def capture(link, output, seconds, gain, bypass):
    if request(link, STATUS)[0] != 0:
        raise DebugLinkError("FM sample stream is already in use")
    if bypass and not diagnostics(link)["flags"] & AVAILABLE:
        raise DebugLinkError("this firmware or receiver has no upstream filter bypass")
    samples, lost = 0, 0
    gaps = []
    report = {"rate": 8000, "gain": gain, "profile": "upstream-bypass" if bypass else "rx-ram"}
    request(link, OPEN_RX_BYPASS if bypass else OPEN_RX, gain)
    try:
        wait_for(link, lambda l: request(l, STATUS)[0], lambda state: state == 1)
        if bypass:
            report["active"] = diagnostics(link)
            if not report["active"]["flags"] & ACTIVE:
                raise DebugLinkError("upstream filter bypass failed readback")
        print("Receiving", flush=True)
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            packet = request(link, READ)
            gap_count, = struct.unpack_from("<H", packet)
            if gap_count != lost:
                gaps.append(samples)
                lost = gap_count
            if len(packet) > 2:
                output.write(packet[2:])
                samples += len(packet) - 2
            else:
                time.sleep(.012)
    finally:
        request(link, STOP)
        wait_for(link, lambda l: request(l, STATUS)[0], lambda state: state == 0)
        if bypass:
            report["restored"] = wait_for(link, diagnostics, lambda r: not r["flags"] & ACTIVE)
            if not report["restored"]["flags"] & RESTORED:
                raise DebugLinkError("receiver filter restoration did not pass readback")
    return dict(report, samples=samples, gap_samples=gaps)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Programming cable serial port")
    parser.add_argument("--gain", type=int, default=1)
    parser.add_argument("--seconds", type=float, default=12)
    parser.add_argument("--upstream-bypass", action="store_true")
    parser.add_argument("output", type=Path, help="Path for the signed-byte PCM")
    args = parser.parse_args()
    if not 1 <= args.gain <= 32 or not 0.2 <= args.seconds <= 60:
        parser.error("use gain 1–32 and a duration of 0.2–60 seconds")
    try:
        with DebugLink(args.port, timeout=.65) as link, args.output.open("xb") as output:
            report = capture(link, output, args.seconds, args.gain, args.upstream_bypass)
    except (DebugLinkError, OSError, struct.error) as error:
        parser.exit(1, f"capture_fm_rx: {error}\n")
    serialized = json.dumps(report, indent=2) + "\n"
    with args.output.with_suffix(".json").open("x", encoding="utf-8") as sidecar:
        sidecar.write(serialized)
    print(serialized, end="")


if __name__ == "__main__":
    main()
