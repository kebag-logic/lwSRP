#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Turn captured MRP frames into seeds for the MRP receive-path harnesses.

Usage: import_pcap.py --out SEEDS_DIR CAPTURE.pcap [CAPTURE.pcap ...]
       import_pcap.py --self-test

Reads classic pcap files of Ethernet frames (microsecond or nanosecond, either
byte order) and keeps MSRP, MVRP and MMRP frames (IEEE 802.1Q-2018 Table
10-2). The Ethernet addresses and every IEEE 802.1Q C-tag (0x8100) or S-tag
(0x88A8), stacked or not, are dropped, leaving the MRPDU that mrp_rx() takes.
Each distinct MRPDU is written as a receive record (fuzz_record.h) for its
application's harness, and as an mrpdu seed (an application octet, then the
PDU) whose name also names the application. A record that runs past the end
of its file is reported and skipped. The PDUs keep their stream and address
values, so keep imported seeds out of the repository. Exits non-zero, naming
the file, for a file that is not a classic Ethernet pcap file.
--self-test imports synthetic captures and checks every rule above.
Issue: kebag-logic/lwSRP#24.
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys
import tempfile

PCAP_MAGICS = {
    bytes.fromhex("d4c3b2a1"): "<",
    bytes.fromhex("4d3cb2a1"): "<",
    bytes.fromhex("a1b2c3d4"): ">",
    bytes.fromhex("a1b23c4d"): ">",
}
PCAP_HEADER = 24
RECORD_HEADER = 16
LINKTYPE_ETHERNET = 1
# IEEE 802.1Q C-VLAN and S-VLAN tag protocol identifiers.
VLAN_TAGS = {0x8100, 0x88A8}
# Table 10-2 EtherTypes, each with its harness and fuzz_mrpdu.c application octet.
APPLICATIONS = {0x22EA: ("msrp", 0), 0x88F5: ("mvrp", 1), 0x88F6: ("mmrp", 2)}
RECORD_RX = 0
RECORD_MAX = 0xFFFF


class CaptureError(Exception):
    """A file that this importer cannot read as a classic Ethernet capture."""


def frames(path):
    """Yield each Ethernet frame of a classic pcap file."""
    data = path.read_bytes()
    if len(data) < PCAP_HEADER:
        raise CaptureError(f"{path}: shorter than a pcap file header")
    order = PCAP_MAGICS.get(data[:4])
    if order is None:
        raise CaptureError(f"{path}: not a classic pcap file (pcapng is not read)")
    if struct.unpack(order + "I", data[20:24])[0] != LINKTYPE_ETHERNET:
        raise CaptureError(f"{path}: not an Ethernet capture")
    offset = PCAP_HEADER
    while offset < len(data):
        if offset + RECORD_HEADER > len(data):
            print(f"{path}: record header at octet {offset} is truncated; skipped", file=sys.stderr)
            return
        captured = struct.unpack(order + "I", data[offset + 8:offset + 12])[0]
        start = offset + RECORD_HEADER
        if start + captured > len(data):
            print(f"{path}: frame at octet {offset} is truncated; skipped", file=sys.stderr)
            return
        yield data[start:start + captured]
        offset = start + captured


def mrpdu(frame):
    """The EtherType and MRPDU of a frame, past its addresses and tags."""
    offset = 12
    while len(frame) >= offset + 2 and struct.unpack(">H", frame[offset:offset + 2])[0] in VLAN_TAGS:
        offset += 4
    if len(frame) < offset + 3:
        return None, b""
    return struct.unpack(">H", frame[offset:offset + 2])[0], frame[offset + 2:]


def write(directory, name, content):
    directory.mkdir(parents=True, exist_ok=True)
    (directory / name).write_bytes(content)


def import_captures(out, captures):
    """Write the seeds of every capture; return the number of distinct MRPDUs."""
    seen = set()
    for capture in captures:
        for frame in frames(capture):
            ethertype, pdu = mrpdu(frame)
            if ethertype not in APPLICATIONS or (ethertype, pdu) in seen:
                continue
            seen.add((ethertype, pdu))
            harness, application = APPLICATIONS[ethertype]
            pdu = pdu[:RECORD_MAX]
            digest = hashlib.sha1(pdu).hexdigest()[:12]
            write(out / harness, f"capture-{digest}", bytes([RECORD_RX]) + struct.pack(">H", len(pdu)) + pdu)
            write(out / "mrpdu", f"capture-{harness}-{digest}", bytes([application]) + pdu)
    return len(seen)


# ---- self-test ------------------------------------------------------------

def synthetic_frame(ethertype, pdu, tags=()):
    out = bytes.fromhex("0180c200000e") + bytes.fromhex("020000000001")
    for tpid in tags:
        out += struct.pack(">HH", tpid, 2)
    return out + struct.pack(">H", ethertype) + pdu


def synthetic_capture(frames_in, order="<", truncate_last=0):
    out = struct.pack(order + "IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, LINKTYPE_ETHERNET)
    for i, frame in enumerate(frames_in):
        body = frame[:len(frame) - truncate_last] if i == len(frames_in) - 1 else frame
        out += struct.pack(order + "IIII", 0, 0, len(frame), len(frame)) + body
    return out


def check(condition, what):
    if not condition:
        raise SystemExit(f"import_pcap self-test failed: {what}")


def run_case(work, name, content):
    """Import one synthetic capture; return the written seed paths, or the error."""
    capture = work / f"{name}.pcap"
    capture.write_bytes(content)
    out = work / name
    try:
        import_captures(out, [capture])
    except CaptureError as error:
        return str(error)
    return sorted(str(f.relative_to(out)) for f in out.rglob("*") if f.is_file())


def self_test():
    pdu = bytes.fromhex("000102000100026c00000000")
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        tagged = [synthetic_frame(0x88F5, pdu, (0x8100,)), synthetic_frame(0x88F6, pdu, (0x88A8, 0x8100))]
        files = run_case(work, "tags", synthetic_capture(tagged, order=">"))
        check(sum(f.startswith("mvrp/") for f in files) == 1, "a C-tagged MVRP frame is kept")
        check(sum(f.startswith("mmrp/") for f in files) == 1, "a stacked S-tag and C-tag are dropped")
        check(sum(f.startswith("mrpdu/") for f in files) == 2, "one PDU under two EtherTypes gives two seeds")
        check(isinstance(run_case(work, "short", b"\xd4\xc3\xb2\xa1"), str), "a short file is refused by name")
        check(isinstance(run_case(work, "pcapng", bytes.fromhex("0a0d0d0a") + bytes(28)), str), "pcapng is refused")
        cut = synthetic_capture([synthetic_frame(0x22EA, pdu), synthetic_frame(0x22EA, pdu + b"\x01")], truncate_last=3)
        check(run_case(work, "truncated", cut) == sorted(["msrp/capture-" + hashlib.sha1(pdu).hexdigest()[:12],
                                                         "mrpdu/capture-msrp-" + hashlib.sha1(pdu).hexdigest()[:12]]),
              "a truncated last frame is skipped and the earlier one kept")
    print("import_pcap self-test: tags, two EtherTypes, short, pcapng and truncated cases pass")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=Path, help="seed directory, as make_seeds writes")
    parser.add_argument("--self-test", action="store_true", help="check the importer on synthetic captures")
    parser.add_argument("captures", type=Path, nargs="*")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if args.out is None or not args.captures:
        parser.error("give --out and at least one capture, or --self-test")
    try:
        count = import_captures(args.out, args.captures)
    except (CaptureError, OSError) as error:
        print(f"import_pcap: {error}", file=sys.stderr)
        return 1
    print(f"import_pcap: {count} distinct MRPDUs written")
    return 0


if __name__ == "__main__":
    sys.exit(main())
