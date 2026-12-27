#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Andreas Öhman. See LICENSE.
"""Writes vectors.h: frames built by macverify.py, for host_test.c.

macverify.py is a separate implementation of the frame format and the MAC, so
the C code is checked against something other than itself. Everything is on the
made-up example network of the specification.

    python gen_vectors.py            (writes vectors.h next to this file)
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", ".."))
sys.dont_write_bytecode = True
import macverify as mv  # noqa: E402

KEY, HOME = mv.EXAMPLE_KEY, mv.EXAMPLE_HOME_ID

# (src, dst, Z-Wave seq, body, dl_describe's line). A response's line follows
# from the request before it.
CONVERSATION = [
    (1, 2, 1, "10 0a 10 0c 00 20 03f0 7019",
     "1->2 req 10 flag 00 r 03f0 7019"),
    (2, 1, 1, "10 09 08 0d 00 0000 0000",
     "2->1 rsp 08 flag 00 03f0=0000 7019=0000"),
    (3, 1, 2, "10 1d 17 0c 02 82 0300 030f 7001 7003 03f0 7100 0323 0326 0327 0304 0859 52",
     "3->1 req 17 flag 02 w 0300=0859 030f=52 r 7001 7003 03f0 7100 0323 0326 0327 0304"),
    (1, 3, 5, "10 14 0f 0d 00 01 0000 0000 0000 0028 0000 0000 08c0",
     "1->3 rsp 0f flag 00 7001=01 7003=0000 03f0=0000 7100=0000 0323=0028 0326=0000"
     " 0327=0000 0304=08c0"),
    (3, 1, 3, "10 24 15 0c 02 f0 7001 7003 03f0 7100 0323 0326 0327 0301 0302 0303 0304 0305"
              " 0306 0307 0325",
     "3->1 req 15 flag 02 r 7001 7003 03f0 7100 0323 0326 0327 0301 0302 0303 0304 0305 0306"
     " 0307 0325"),
    (1, 3, 6, "10 22 0d 0d 00 01 0000 0000 0000 0028 0000 0000 0866 02bc 0dac 08c0 0866 02bc"
              " 0dac 0032",
     "1->3 rsp 0d flag 00 7001=01 7003=0000 03f0=0000 7100=0000 0323=0028 0326=0000 0327=0000"
     " 0301=0866 0302=02bc 0303=0dac 0304=08c0 0305=0866 0306=02bc 0307=0dac 0325=0032"),
    (3, 1, 4, "10 21 16 0c 02 83 0301 0300 030f 7001 7003 03f0 7100 0323 0326 0327 0304"
              " 0898 0859 52",
     "3->1 req 16 flag 02 w 0301=0898 0300=0859 030f=52 r 7001 7003 03f0 7100 0323 0326 0327"
     " 0304"),
    (1, 3, 7, "50 14 0e 0d 00 01 0000 0000 0000 0028 0000 0000 08c0",
     "1->3 p50 rsp 0e flag 00 7001=01 7003=0000 03f0=0000 7100=0000 0323=0028 0326=0000"
     " 0327=0000 0304=08c0"),
    (1, 3, 8, "10 0e 12 0c 00 02 0320 0321 0708 012c",
     "1->3 req 12 flag 00 w 0320=0708 0321=012c"),
    (3, 1, 8, "10 05 0a 0d 00",
     "3->1 rsp 0a flag 00 done"),
    (7, 1, 9, "10 1d 11 0c 06 82 0300 030f 7001 7003 03f0 7100 0323 0326 0327 0304 0859 52",
     "7->1 req 11 flag 06 w 0300=0859 030f=52 r 7001 7003 03f0 7100 0323 0326 0327 0304"),
    (1, 7, 9, "10 05 09 0d 01",
     "1->7 rsp 09 flag 01 refused"),
    (1, 2, 10, "10 09 08 0d 00 0000 0000",
     "1->2 rsp 08 flag 00 unpaired 4B"),
]


def cbytes(b):
    rows = [b[i:i + 14] for i in range(0, len(b), 14)]
    return "\n      ".join(" ".join("0x%02x," % x for x in r) for r in rows)


def main():
    out = ["/* SPDX-License-Identifier: MIT",
           " * Copyright (c) 2026 Andreas Öhman. See LICENSE. */",
           "/* Written by gen_vectors.py from macverify.py: do not edit. */",
           "#pragma once", "",
           "#include <stdint.h>", "",
           "#define VEC_HOME 0x%su" % HOME,
           "static const uint8_t VEC_KEY[16] = {\n      %s\n};" % cbytes(KEY), "",
           "static const struct {",
           "    uint8_t src, dst, seq, len;",
           "    const char *line;           /* dl_describe()'s, in this order */",
           "    uint8_t frame[64];",
           "} VEC_TALK[] = {"]
    for src, dst, seq, body, line in CONVERSATION:
        body = "".join(body.split())
        fr = mv.build_frame(mv.payload(body, KEY), HOME, src, dst, seq)
        assert mv.check_frame(fr, KEY)["mac_ok"]
        out.append('    { %d, %d, %d, %d,\n      "%s",\n    { %s } },'
                   % (src, dst, seq, len(fr), line, cbytes(fr)))
    out += ["};", "", "static const struct {", "    uint8_t len, mac[4], body[48];",
            "} VEC_MAC[] = {"]
    # every padding case, and the specification's own examples
    bodies = [bytes(range(1, n + 1)) for n in range(1, 42)]
    bodies += [bytes.fromhex("".join(b.split())) for b, _ in mv._VECTORS_BODY]
    for b in bodies:
        out.append("    { %d, { %s }, {\n      %s } }," % (len(b), cbytes(mv.mac(b, KEY)), cbytes(b)))
    out += ["};", "", "/* the specification's frames: request, ACK, routed request, routed ACK */",
            "static const struct {", "    uint8_t len, frame[64];", "} VEC_FRAME[] = {"]
    for f in mv._VECTORS_FRAME:
        b = bytes.fromhex("".join(f.split()))
        out.append("    { %d, {\n      %s } }," % (len(b), cbytes(b)))
    out.append("};")
    with open(os.path.join(HERE, "vectors.h"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
