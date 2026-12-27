#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Andreas Öhman. See LICENSE.
"""DEVIlink / Danfoss Link MAC and frame tool.

Computes and checks the 4-byte XTEA-CBC-MAC that ends every DEVIlink PDU. It
also builds and checks complete Z-Wave frames carrying one. See
devilink-protocol-specification.md, sections 2, 4 and 8.

What depends on what:
  * The MAC covers only the DEVIlink body (from the sub-protocol byte, 0x10 or
    0x50, up to the MAC). It depends only on the 128-bit **network key**, never
    on the home ID or the node ids.
  * The Z-Wave checksum covers the whole frame, so it depends on the **home ID**.

Each installation has its own key, sent in clear when a node is included
(spec section 8.4). No key is built into this file: pass yours with --key or in
the DEVILINK_KEY environment variable. The example key and home ID used in the
spec are only used by `selftest`.

Library use:
    import macverify as mv
    key = bytes.fromhex("00112233445566778899AABBCCDDEEFF")
    body = bytes.fromhex("100a100c002003f07019")
    mv.mac(body, key)                          # -> b'\\x6e\\x42\\xd5\\x64'
    pl = mv.payload(body, key)                 # 91 00 02 <body> <mac>
    fr = mv.build_frame(pl, home_id="C0FFEE01", src=1, dst=2, seq=1)
    mv.check_frame(fr, key)                    # dict with checksum_ok, mac_ok, ...

Command line:
    macverify.py mac    --key HEX  BODY_HEX
    macverify.py verify --key HEX  FRAME_HEX     (a full Z-Wave frame, or a payload starting 91 00 02)
    macverify.py build  --key HEX  --home-id HEX --src N --dst N [--seq N] [--no-ack] BODY_HEX
    macverify.py selftest

Hex arguments may contain spaces if quoted. Requires Python 3.6 or later; no
other dependencies.
"""
import argparse
import os
import sys

MP_HEADER = b"\x91\x00\x02"      # COMMAND_CLASS_MANUFACTURER_PROPRIETARY, Danfoss 0x0002
MAC_SUBPROTOCOLS = (0x10, 0x50)   # sub-protocols whose PDUs carry LEN and a MAC

SINGLECAST, ACK = 0x01, 0x03
ROUTED, ACK_REQ = 0x80, 0x40


# --------------------------------------------------------------------------
# XTEA-CBC-MAC
# --------------------------------------------------------------------------

def _key_words(key):
    key = _as_bytes(key)
    if len(key) != 16:
        raise ValueError("the network key must be 16 bytes, got %d" % len(key))
    return [int.from_bytes(key[i:i + 4], "big") for i in range(0, 16, 4)]


def _xtea(v0, v1, K):
    """XTEA encrypt one 64-bit block: 32 rounds, big-endian words."""
    s = 0
    d = 0x9E3779B9
    m = 0xFFFFFFFF
    for _ in range(32):
        v0 = (v0 + ((((v1 << 4 & m) ^ (v1 >> 5)) + v1 & m) ^ (s + K[s & 3] & m))) & m
        s = (s + d) & m
        v1 = (v1 + ((((v0 << 4 & m) ^ (v0 >> 5)) + v0 & m) ^ (s + K[(s >> 11) & 3] & m))) & m
    return v0, v1


def mac(body, key):
    """The 4-byte MAC over `body`, the DEVIlink PDU from the 0x10/0x50 byte up to
    (not including) the MAC.

    CBC-MAC with IV 0. Padding (0x80 then zeros) is added only when the body is
    not already a multiple of 8 bytes. The output is the second word of the
    final chain value, big-endian.
    """
    K = _key_words(key)
    m = bytearray(_as_bytes(body))
    if len(m) % 8:
        m.append(0x80)
        while len(m) % 8:
            m.append(0)
    v0 = v1 = 0
    for i in range(0, len(m), 8):
        v0 ^= int.from_bytes(m[i:i + 4], "big")
        v1 ^= int.from_bytes(m[i + 4:i + 8], "big")
        v0, v1 = _xtea(v0, v1, K)
    return v1.to_bytes(4, "big")


def payload(body, key):
    """A full application payload: 91 00 02 <body> <mac>."""
    body = _as_bytes(body)
    if len(body) < 2 or body[1] != len(body):
        raise ValueError("body LEN byte (%s) does not match its length (%d)"
                         % ("%02x" % body[1] if len(body) > 1 else "missing", len(body)))
    return MP_HEADER + body + mac(body, key)


def split_payload(pl):
    """Split '91 00 02 <body> <mac> ...' into (body, mac), or None if the
    payload is not a MACed DEVIlink PDU."""
    pl = _as_bytes(pl)
    if pl[:3] != MP_HEADER or len(pl) < 5:
        return None
    d = pl[3:]
    if d[0] not in MAC_SUBPROTOCOLS:
        return None
    ln = d[1]
    if ln < 2 or len(d) < ln + 4:
        return None
    return d[:ln], d[ln:ln + 4]


def verify_payload(pl, key):
    """True if the payload's MAC is correct for `key`, False if not, None if it
    carries no MAC (not a 0x10/0x50 PDU, or truncated)."""
    parts = split_payload(pl)
    if parts is None:
        return None
    body, tag = parts
    return mac(body, key) == tag


# --------------------------------------------------------------------------
# Z-Wave frames (classic 9.6/40 kbps, G.9959 Annex A)
#   home(4) src p1 p2 len dst [routing header] payload... cks
# --------------------------------------------------------------------------

def checksum(data):
    """Standard Z-Wave checksum: 0xFF XOR every byte."""
    x = 0xFF
    for b in data:
        x ^= b
    return x


def build_frame(pl, home_id, src, dst, seq=1, ack_req=True):
    """Wrap an application payload in a direct singlecast Z-Wave frame."""
    home = _home(home_id)
    pl = _as_bytes(pl)
    p1 = SINGLECAST | (ACK_REQ if ack_req else 0)
    length = 9 + len(pl) + 1
    head = home + bytes([src, p1, seq & 0x0F, length, dst]) + pl
    return head + bytes([checksum(head)])


def build_ack(home_id, src, dst, seq):
    """A MAC-layer ACK. It echoes the sequence number of the frame it answers."""
    head = _home(home_id) + bytes([src, ACK, seq & 0x0F, 10, dst])
    return head + bytes([checksum(head)])


def parse_frame(fr):
    """Split a Z-Wave frame into its fields. Handles routed frames."""
    fr = _as_bytes(fr)
    if len(fr) < 10:
        raise ValueError("a Z-Wave frame is at least 10 bytes, got %d" % len(fr))
    f = dict(home_id=fr[0:4].hex().upper(), src=fr[4], p1=fr[5], p2=fr[6],
             length=fr[7], dst=fr[8], cks=fr[-1],
             header_type=fr[5] & 0x0F, routed=bool(fr[5] & ROUTED),
             ack_req=bool(fr[5] & ACK_REQ), seq=fr[6] & 0x0F)
    f["checksum_ok"] = checksum(fr[:-1]) == fr[-1]
    f["length_ok"] = fr[7] == len(fr)
    rest = fr[9:-1]
    if f["routed"] and len(rest) >= 2:
        nrep = rest[1] >> 4
        f["route_flags"] = rest[0]
        f["hop"] = rest[1] & 0x0F
        f["route"] = list(rest[2:2 + nrep])
        rest = rest[2 + nrep:]
    f["payload"] = bytes(rest)
    return f


def check_frame(fr, key=None):
    """Parse a frame and check its checksum and, given a key, its MAC.
    mac_ok is None when there is no key or the payload carries no MAC."""
    f = parse_frame(fr)
    f["mac_ok"] = verify_payload(f["payload"], key) if key is not None else None
    return f


# --------------------------------------------------------------------------
# helpers
# --------------------------------------------------------------------------

def _as_bytes(x):
    if isinstance(x, str):
        return bytes.fromhex(x.replace(" ", "").replace(":", ""))
    return bytes(x)


def _home(home_id):
    h = _as_bytes(home_id)
    if len(h) != 4:
        raise ValueError("the home ID must be 4 bytes, got %d" % len(h))
    return h


# --------------------------------------------------------------------------
# self-test: the examples from the specification
# --------------------------------------------------------------------------

EXAMPLE_KEY = bytes.fromhex("00112233445566778899AABBCCDDEEFF")
EXAMPLE_HOME_ID = "C0FFEE01"

_VECTORS_BODY = [      # (body, MAC) under EXAMPLE_KEY
    ("10 0a 10 0c 00 20 03 f0 70 19", "6e 42 d5 64"),
    ("10 09 08 0d 00 00 00 00 00", "2a b2 17 a0"),
    ("10 05 0a 0d 00", "9c 65 f5 95"),
    ("10 0e 12 0c 00 02 03 20 03 21 07 08 01 2c", "b9 05 4f 97"),     # 16 bytes: no padding
    ("50 14 0f 0d 00 01 00 00 00 00 00 00 00 28 00 00 00 00 08 c0", "73 cd 3c cd"),
    ("10 22 0d 0d 00 01 00 00 00 00 00 00 00 28 00 00 00 00 08 66 02 bc 0d ac"
     " 08 c0 08 66 02 bc 0d ac 00 32", "47 7b f0 5c"),
]

_VECTORS_FRAME = [     # complete frames on EXAMPLE_HOME_ID
    "c0 ff ee 01 01 41 01 1b 02 91 00 02 10 0a 10 0c 00 20 03 f0 70 19 6e 42 d5 64 c5",
    "c0 ff ee 01 02 03 01 0a 01 24",
    "c0 ff ee 01 01 81 04 1e 08 00 11 02 91 00 02 10 0a 11 0c 00 20 03 f0 70 19 a4 80 b3 66 71",
    "c0 ff ee 01 08 c1 04 0d 01 03 1f 02 f0",
]


def selftest():
    ok = True
    for body, tag in _VECTORS_BODY:
        good = mac(body, EXAMPLE_KEY) == _as_bytes(tag)
        ok &= good
        print("%s  mac   %s" % ("ok " if good else "BAD", body[:47]))
    for fr in _VECTORS_FRAME:
        f = check_frame(fr, EXAMPLE_KEY)
        good = f["checksum_ok"] and f["length_ok"] and f["mac_ok"] is not False
        ok &= good
        print("%s  frame %s" % ("ok " if good else "BAD", fr[:47]))
    rebuilt = build_frame(payload("10 0a 10 0c 00 20 03 f0 70 19", EXAMPLE_KEY),
                          EXAMPLE_HOME_ID, src=1, dst=2, seq=1)
    good = rebuilt == _as_bytes(_VECTORS_FRAME[0])
    ok &= good
    print("%s  build_frame round trip" % ("ok " if good else "BAD"))
    good = build_ack(EXAMPLE_HOME_ID, src=2, dst=1, seq=1) == _as_bytes(_VECTORS_FRAME[1])
    ok &= good
    print("%s  build_ack" % ("ok " if good else "BAD"))
    print("all passed" if ok else "FAILED")
    return ok


# --------------------------------------------------------------------------
# command line
# --------------------------------------------------------------------------

def _key_arg(args):
    k = args.key or os.environ.get("DEVILINK_KEY")
    if not k:
        sys.exit("no key: pass --key HEX or set DEVILINK_KEY")
    return _as_bytes(k)


def main(argv=None):
    ap = argparse.ArgumentParser(description="DEVIlink MAC and Z-Wave frame tool")
    sub = ap.add_subparsers(dest="cmd")

    p = sub.add_parser("mac", help="print the MAC of a DEVIlink body")
    p.add_argument("--key", help="16-byte network key, hex (or set DEVILINK_KEY)")
    p.add_argument("body", nargs="+", help="body hex, from the 0x10/0x50 byte up to the MAC")

    p = sub.add_parser("verify", help="check a Z-Wave frame or a 91 00 02 payload")
    p.add_argument("--key", help="16-byte network key, hex (or set DEVILINK_KEY)")
    p.add_argument("frame", nargs="+", help="frame or payload hex")

    p = sub.add_parser("build", help="build a complete direct singlecast frame")
    p.add_argument("--key", help="16-byte network key, hex (or set DEVILINK_KEY)")
    p.add_argument("--home-id", required=True, help="4-byte home ID, hex")
    p.add_argument("--src", type=int, required=True)
    p.add_argument("--dst", type=int, required=True)
    p.add_argument("--seq", type=int, default=1, help="Z-Wave sequence number 1-15")
    p.add_argument("--no-ack", action="store_true", help="clear the ACK Req bit")
    p.add_argument("body", nargs="+", help="body hex, from the 0x10 byte up to the MAC")

    sub.add_parser("selftest", help="check against the specification's examples")

    args = ap.parse_args(argv)
    if args.cmd == "selftest":
        return 0 if selftest() else 1
    if args.cmd == "mac":
        print(mac("".join(args.body), _key_arg(args)).hex(" "))
        return 0
    if args.cmd == "build":
        pl = payload("".join(args.body), _key_arg(args))
        print(build_frame(pl, args.home_id, args.src, args.dst, args.seq,
                          ack_req=not args.no_ack).hex(" "))
        return 0
    if args.cmd == "verify":
        data = _as_bytes("".join(args.frame))
        key = _key_arg(args)
        if data[:3] == MP_HEADER:
            r = verify_payload(data, key)
            print("MAC " + {True: "ok", False: "MISMATCH", None: "not present"}[r])
            return 0 if r else 1
        f = check_frame(data, key)
        route = ""
        if f["routed"]:
            route = "  via %s hop %X flags %02x" % (",".join(map(str, f["route"])),
                                                   f["hop"], f["route_flags"])
        print("home %s  %d -> %d  seq %d%s" % (f["home_id"], f["src"], f["dst"], f["seq"], route))
        print("checksum %s, length %s, MAC %s" % (
            "ok" if f["checksum_ok"] else "BAD",
            "ok" if f["length_ok"] else "BAD",
            {True: "ok", False: "MISMATCH", None: "not present"}[f["mac_ok"]]))
        return 0 if f["checksum_ok"] and f["length_ok"] and f["mac_ok"] is not False else 1
    ap.print_help()
    return 2


if __name__ == "__main__":
    sys.exit(main())
