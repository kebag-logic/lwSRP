#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Turn captured MRP frames into seeds for the MRP receive-path harnesses.

Usage: import_pcap.py --out SEEDS_DIR CAPTURE.pcap [CAPTURE.pcap ...]

Reads classic pcap files of Ethernet frames (microsecond or nanosecond, either
byte order) and keeps MSRP, MVRP and MMRP frames (IEEE 802.1Q-2018 Table
10-2). The Ethernet header, any 802.1Q tag and the MAC addresses are dropped,
leaving the MRPDU that mrp_rx() takes. Each distinct MRPDU is written as a
receive record (fuzz_record.h) for its application's harness, and as an
mrpdu seed (an application octet, then the PDU). The PDUs keep their stream
and address values, so keep imported seeds out of the repository. Exits
non-zero on an unreadable file.
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys

PCAP_MAGICS = {
    bytes.fromhex("d4c3b2a1"): "<",
    bytes.fromhex("4d3cb2a1"): "<",
    bytes.fromhex("a1b2c3d4"): ">",
    bytes.fromhex("a1b23c4d"): ">",
}
LINKTYPE_ETHERNET = 1
ETHERTYPE_VLAN = 0x8100
# Table 10-2 EtherTypes, each with its harness and fuzz_mrpdu.c application octet.
APPLICATIONS = {0x22EA: ("msrp", 0), 0x88F5: ("mvrp", 1), 0x88F6: ("mmrp", 2)}
RECORD_RX = 0
RECORD_MAX = 0xFFFF


def frames(path):
    """Yield each Ethernet frame of a classic pcap file."""
    data = path.read_bytes()
    order = PCAP_MAGICS.get(data[:4])
    if order is None:
        raise SystemExit(f"{path}: not a classic pcap file (pcapng is not read)")
    if struct.unpack(order + "I", data[20:24])[0] != LINKTYPE_ETHERNET:
        raise SystemExit(f"{path}: not an Ethernet capture")
    offset = 24
    while offset + 16 <= len(data):
        captured = struct.unpack(order + "I", data[offset + 8:offset + 12])[0]
        yield data[offset + 16:offset + 16 + captured]
        offset += 16 + captured


def mrpdu(frame):
    """The EtherType and MRPDU of a frame, past its addresses and tags."""
    offset = 12
    while len(frame) >= offset + 2 and struct.unpack(">H", frame[offset:offset + 2])[0] == ETHERTYPE_VLAN:
        offset += 4
    if len(frame) < offset + 3:
        return None, b""
    return struct.unpack(">H", frame[offset:offset + 2])[0], frame[offset + 2:]


def write(directory, name, content):
    directory.mkdir(parents=True, exist_ok=True)
    (directory / name).write_bytes(content)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=Path, required=True, help="seed directory, as make_seeds writes")
    parser.add_argument("captures", type=Path, nargs="+")
    args = parser.parse_args()
    seen = set()
    for capture in args.captures:
        for frame in frames(capture):
            ethertype, pdu = mrpdu(frame)
            if ethertype not in APPLICATIONS or (ethertype, pdu) in seen:
                continue
            seen.add((ethertype, pdu))
            harness, application = APPLICATIONS[ethertype]
            pdu = pdu[:RECORD_MAX]
            name = "capture-" + hashlib.sha1(pdu).hexdigest()[:12]
            write(args.out / harness, name, bytes([RECORD_RX]) + struct.pack(">H", len(pdu)) + pdu)
            write(args.out / "mrpdu", name, bytes([application]) + pdu)
    print(f"import_pcap: {len(seen)} distinct MRPDUs written")
    return 0


if __name__ == "__main__":
    sys.exit(main())
