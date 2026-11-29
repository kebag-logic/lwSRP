#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Turn captured MRP frames into seeds for the MRP receive-path harnesses.

Usage: import_pcap.py --out SEEDS_DIR CAPTURE.pcap [CAPTURE.pcap ...]
       import_pcap.py --self-test

Reads classic pcap files of Ethernet frames (microsecond or nanosecond, either
byte order) and keeps MSRP, MVRP and MMRP frames (IEEE 802.1Q-2018 Table
10-2). The Ethernet addresses are dropped, and so is every IEEE 802.1Q C-tag
(0x8100) or S-tag (0x88A8), stacked or not, leaving the MRPDU that mrp_rx()
takes.
Each distinct MRPDU is written as a receive record (fuzz_record.h) for its
application's harness, and as an mrpdu seed (an application octet, then the
PDU) whose name also names the application. A record that runs past the end
of its file is reported and skipped. The PDUs keep their stream and address
values, so keep imported seeds out of the repository. Exits non-zero, naming
the file, for a file that is not a classic Ethernet pcap file.
--self-test imports synthetic captures and checks every rule above, comparing
the name and content of every seed written.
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
    """Write the seeds of every capture; return how many MRPDUs were written.

    A repeated MRPDU is skipped, so the count is that of distinct MRPDUs.
    """
    seen = set()
    written = 0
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
            written += 1
    return written


# ---- self-test ------------------------------------------------------------
# Each case imports a synthetic capture and compares every seed written, name
# and content, with what the rules above give. The expected values are spelled
# here, not taken from the importer's tables, so a wrong table entry fails.

TEST_PDU = bytes.fromhex("000102000100026c00000000")
TEST_OTHER_PDU = bytes.fromhex("000102000100036c00000000")
# The application octet of each parser seed, as fuzz_mrpdu.c reads it.
TEST_APPLICATION_OCTET = {"msrp": b"\x00", "mvrp": b"\x01", "mmrp": b"\x02"}
# Classic pcap magic numbers: microsecond and nanosecond, as each byte order
# writes them.
TEST_MAGICS = {"usec": 0xA1B2C3D4, "nsec": 0xA1B23C4D}


def synthetic_frame(ethertype, pdu, tags=()):
    """An Ethernet frame from a locally administered source, with tags."""
    out = bytes.fromhex("0180c200000e") + bytes.fromhex("020000000009")
    for tpid in tags:
        out += tpid.to_bytes(2, "big") + (2).to_bytes(2, "big")
    return out + ethertype.to_bytes(2, "big") + pdu


def synthetic_capture(frames_in, order="<", magic=TEST_MAGICS["usec"], linktype=1, tail=b""):
    out = struct.pack(order + "IHHiIII", magic, 2, 4, 0, 0, 65535, linktype)
    for frame in frames_in:
        out += struct.pack(order + "IIII", 0, 0, len(frame), len(frame)) + frame
    return out + tail


def expected_seeds(harness, pdu):
    """The receive seed and the parser seed of one MRPDU, by file name."""
    digest = hashlib.sha1(pdu).hexdigest()[:12]
    return {
        f"{harness}/capture-{digest}": b"\x00" + len(pdu).to_bytes(2, "big") + pdu,
        f"mrpdu/capture-{harness}-{digest}": TEST_APPLICATION_OCTET[harness] + pdu,
    }


def check(condition, what):
    if not condition:
        raise SystemExit(f"import_pcap self-test failed: {what}")


def run_case(work, name, content):
    """Import one capture: (count, {seed name: content}), or the refusal text."""
    capture = work / f"{name}.pcap"
    capture.write_bytes(content)
    out = work / name
    try:
        count = import_captures(out, [capture])
    except CaptureError as error:
        return str(error)
    return count, {str(f.relative_to(out)): f.read_bytes() for f in out.rglob("*") if f.is_file()}


def check_formats(work):
    """Every magic in each byte order; tags dropped; other EtherTypes and repeats skipped."""
    frames = [synthetic_frame(0x22EA, TEST_PDU), synthetic_frame(0x88F5, TEST_PDU, (0x8100,)),
              synthetic_frame(0x88F6, TEST_OTHER_PDU, (0x88A8, 0x8100)), synthetic_frame(0x0800, bytes(40)),
              synthetic_frame(0x22EA, TEST_PDU)]
    want = {**expected_seeds("msrp", TEST_PDU), **expected_seeds("mvrp", TEST_PDU),
            **expected_seeds("mmrp", TEST_OTHER_PDU)}
    for order in "<>":
        for kind, magic in TEST_MAGICS.items():
            result = run_case(work, f"formats-{kind}-{'le' if order == '<' else 'be'}",
                              synthetic_capture(frames, order, magic))
            check(result == (3, want), f"the {kind} {order} capture gives each distinct MRPDU's seeds exactly")


def check_refusals(work):
    """Files that are not classic Ethernet captures are refused, naming them."""
    refusals = {"short": b"\xd4\xc3\xb2\xa1", "pcapng": bytes.fromhex("0a0d0d0a") + bytes(28),
                "not-ethernet": synthetic_capture([synthetic_frame(0x22EA, TEST_PDU)], linktype=105)}
    for name, content in refusals.items():
        result = run_case(work, name, content)
        check(isinstance(result, str) and name in result, f"the {name} file is refused by name")


def check_truncation(work):
    """A truncated frame or record header ends the file; earlier frames are kept."""
    kept = synthetic_frame(0x22EA, TEST_PDU)
    # The cut frame is a real MRP frame, so writing it anyway would show.
    cut = synthetic_frame(0x88F5, TEST_OTHER_PDU)
    cut_frame = synthetic_capture([kept]) + struct.pack("<IIII", 0, 0, len(cut) + 4, len(cut) + 4) + cut
    cut_header = synthetic_capture([kept], tail=bytes(9))
    for name, content in (("cut-frame", cut_frame), ("cut-header", cut_header)):
        check(run_case(work, name, content) == (1, expected_seeds("msrp", TEST_PDU)),
              f"the {name} capture keeps the frame before the truncation")


def self_test():
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        check_formats(work)
        check_refusals(work)
        check_truncation(work)
    print("import_pcap self-test: four formats, tags, EtherTypes, repeats, seed contents, "
          "refusals and truncations pass")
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
