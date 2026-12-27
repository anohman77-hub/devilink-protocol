# DEVIlink / Danfoss Link CC - reverse-engineering notes

Findings from my research, carried out during a few weeks in October 2026, into the **DEVIlink** (Danfoss Link)
wireless floor-heating system: how the Central Controller (CC) talks to its Floor Thermostats
(FT) and Room Sensors (RS), what the CC actually does, and what it takes to replace it.

I did this research because I wanted to build a **[replacement DEVIlink / Danfoss Link CC with
more advanced functionality](my-own-controller-with-advanced-features.md)**, such as optimizing the heating against electricity spot prices.
The stock CC has no local API, and its later Wi-Fi model can only be reached through Danfoss's
cloud. A replacement CC needs to know the protocol exactly, so that is where the work started.

Everything here comes from passive radio captures of a working installation, controlled
experiments on it, a home-built transmitter acting as the controller, the DEVIlink and Danfoss
Link manuals, and static analysis of the CC firmware. The protocol documents and the code contain
no house-specific data: **every example uses a made-up network** (home ID `C0FFEE01`, network key
`00112233445566778899AABBCCDDEEFF`), with checksums and MACs computed to match, so the examples
also work as test vectors.

## What's in the repository

| file | contents |
|---|---|
| [devilink-protocol-specification.md](devilink-protocol-specification.md) | **The protocol.** Radio and link layer (classic Z-Wave at 868.42 MHz, 40 kbps), the DEVIlink PDU inside Z-Wave class `0x91`, the conversations between CC, FT and RS, the register map, the XTEA-CBC-MAC and its key, what happens when the CC disappears, and practical notes on working with captures |
| [devilink-cc-functional-specification.md](devilink-cc-functional-specification.md) | **What the CC does**, feature by feature: setpoints, schedules, holds, heat off, restrictions, floor minimums, alarms and fault behaviour, each traced to what crosses the radio. Also the product's software lineage and the official alternatives (Link CC Wi-Fi and its cloud API) |
| [cc1101-zwave-phy.md](cc1101-zwave-phy.md) | **Building a radio with a TI CC1101.** Verified register settings for receiving and transmitting DEVIlink frames, the polarity and filter details that matter, and antenna placement |
| [zpi7-replacement-cc.md](zpi7-replacement-cc.md) | **Using a Z-Pi 7 (Z-Wave 700) module instead.** Its capabilities and quirks, the Serial API, NVM backup/restore and home-ID rewriting, and the routes onto a DEVIlink network |
| [macverify.py](macverify.py) | **A tool** to compute and check the DEVIlink MAC, verify captured frames and build new ones. Python 3, no dependencies |
| [reference-implementation/](reference-implementation/README.md) | **Example code**: an ESP32 with a CC1101 that listens to an existing network until it knows the home ID, the network key and the rooms, and can then take over as a minimal CC. This cut-down version is tested on a PC only, but the full controller it is based on has been heating my house for about 8 weeks |
| [my-own-controller-with-advanced-features.md](my-own-controller-with-advanced-features.md) | **What my own controller does** with all this: heating planned by the Nord Pool prices and the weather, room models it learns by itself, a price on comfort, and what it has saved so far. Also tips for building something similar. The full controller itself is not published here |

Where to start:

- **To understand the protocol**, read the protocol specification, sections 1-4.
- **To build a replacement controller**, read the functional specification for *what* it must
  do and the protocol specification for *how*, then choose a radio: the CC1101 document (full
  control, can also run as a passive sniffer) or the Z-Pi 7 document (Z-Wave stack included).
  The [reference implementation](reference-implementation/README.md) is a CC1101 controller to
  start from.
- **To find your own home ID, network key and devices**, use the reference implementation's
  sniffer. It only listens.

## Key findings in brief

- The link layer is **standard classic Z-Wave** (ITU-T G.9959, R2: 868.42 MHz, 40 kbps, 2-FSK)
  with the standard checksum. All of the DEVIlink-specific parts sit in a proprietary `0x91`
  payload.
- **All the logic lives in the CC.** The FT is a heat actuator that receives only a 0-255 demand
  value; the RS reads its setpoint and limits from the CC. Schedules, modes, floor minimums and
  the control loop never go over the air.
- Every DEVIlink message carries a 4-byte **XTEA-CBC-MAC** under a 128-bit network-wide key. The
  CC sends the key **in clear** when a device is included, so capturing an inclusion gives it.
- With the original CC unplugged, a **home-built transmitter acting as node 1 was accepted** by
  the thermostats, directly and through repeaters. No part of the protocol needs the original
  CC's hardware.
- When the CC is gone, the floor thermostats **stop heating**. A replacement controller has to
  be reliable.

## macverify.py

The network key comes from `--key` or the `DEVILINK_KEY` environment variable; nothing is built
in. The examples below use the made-up example key.

```
# check the tool against the specification's examples
python macverify.py selftest

# compute the MAC of a DEVIlink body
python macverify.py mac --key 00112233445566778899AABBCCDDEEFF 10 0a 10 0c 00 20 03 f0 70 19
6e 42 d5 64

# verify a captured Z-Wave frame: checksum, length and MAC
python macverify.py verify --key 00112233445566778899AABBCCDDEEFF \
    "c0 ff ee 01 01 41 01 1b 02 91 00 02 10 0a 10 0c 00 20 03 f0 70 19 6e 42 d5 64 c5"
home C0FFEE01  1 -> 2  seq 1
checksum ok, length ok, MAC ok

# build a complete frame
python macverify.py build --key 00112233445566778899AABBCCDDEEFF \
    --home-id C0FFEE01 --src 1 --dst 2 10 0a 10 0c 00 20 03 f0 70 19
```

Your own installation has its own home ID and key. Keep your key private: anyone with it can
command your thermostats.

## Status

The protocol, the MAC and the CC's behaviour are documented as far as they were needed to drive
a real installation; each statement in the documents is marked **confirmed**, *inferred* or
open. Open questions are listed at the end of the protocol and functional specifications.

The work was done on a DEVIlink CC (Mk II) running software 2.5.57, with firmware image 2.7.42
used for static analysis. Later Danfoss Link CC generations may differ.

## License

Copyright (c) 2026 Andreas Öhman.

- **Code:** `macverify.py` and the code in `reference-implementation/` are released under the
  [MIT License](LICENSE). Use them in your own projects, open or closed, as long as the copyright
  notice is kept.
- **Documents:** the `.md` files, except the page about my own controller, are licensed under
  [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/) (see
  [LICENSE-docs](LICENSE-docs)). You may copy, adapt and translate them, also commercially, as
  long as you credit the source and release adapted versions under the same license.
- **Code in the documents:** the code listings, register values, example frames and test vectors in
  the `.md` files are also available under the MIT License, so you can use them in your own software
  without the share-alike condition.
- **My own controller:** all rights reserved for the text of
  [my-own-controller-with-advanced-features.md](my-own-controller-with-advanced-features.md) and the
  pictures in `images/`. The ideas are free: you are welcome to build your own controller with
  everything described there. To reuse the text or pictures, please ask.
- Quotations from Danfoss and DEVI documents are not covered by either license; they remain the
  property of their owners.

All of this applies to the text, the pictures and the code. It places no conditions on implementing
the protocol or building on the ideas described here.

## Disclaimer

This is independent research. It is not affiliated with, endorsed by or supported by Danfoss or
DEVI. DEVIlink and Danfoss Link are trademarks of their respective owners. The information is
provided as is: a heating system controlled by your own software is your responsibility, and
getting it wrong can leave a house unheated or overheated.
