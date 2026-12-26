#!/usr/bin/env python3
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Find the one Pico W updater listening on TCP port 4242 on the local LAN."""

from __future__ import annotations

import concurrent.futures
import ipaddress
import os
import socket
import sys
import time


PORT = 4242
DISCOVERY_SECONDS = 35


def local_address() -> str:
    # UDP connect selects the route without sending a packet.
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.connect(("192.0.2.1", 9))
        return sock.getsockname()[0]


def probe(address: str) -> str | None:
    try:
        with socket.create_connection((address, PORT), timeout=0.12):
            return address
    except OSError:
        return None


def scan(network: ipaddress.IPv4Network, own_address: str) -> list[str]:
    addresses = [str(item) for item in network.hosts() if str(item) != own_address]
    with concurrent.futures.ThreadPoolExecutor(max_workers=64) as executor:
        return sorted(result for result in executor.map(probe, addresses) if result)


def main() -> int:
    own_address = local_address()
    subnet = os.environ.get("RCLINK_OTA_SUBNET", f"{own_address}/24")
    network = ipaddress.ip_network(subnet, strict=False)
    if network.num_addresses > 1024:
        print(
            f"Refusing to scan {network}; set RCLINK_OTA_SUBNET to a /22 or smaller",
            file=sys.stderr,
        )
        return 2

    deadline = time.monotonic() + DISCOVERY_SECONDS
    print(f"Looking for the Pico updater on {network} TCP/{PORT}...", file=sys.stderr)
    while True:
        found = scan(network, own_address)
        if len(found) == 1:
            print(found[0])
            return 0
        if len(found) > 1:
            print(
                "More than one TCP/4242 listener found: " + ", ".join(found),
                file=sys.stderr,
            )
            print("Pass the Pico address explicitly to tools/pico-ota.sh.", file=sys.stderr)
            return 2
        if time.monotonic() >= deadline:
            print("No Pico updater appeared within 35 seconds.", file=sys.stderr)
            return 1
        time.sleep(1)


if __name__ == "__main__":
    raise SystemExit(main())
