# DEVIlink / Danfoss Link - Protocol Specification

A reverse-engineered description of the radio protocol used by the DEVIlink floor-heating system
(Central Controller, Floor Thermostats and Room Sensors). It is based on long passive radio
captures of a working installation, controlled experiments on that installation, an independent
transmitter acting as the controller, and static analysis of the Danfoss CC firmware.

Basis: DEVIlink CC software 2.5.57 on the air, firmware image 2.7.42 for static analysis.

| mark | meaning |
|---|---|
| **confirmed** | proven by a deliberate experiment, or by exact decoding of many frames |
| *inferred* | consistent with all the evidence but not proven directly |
| unknown | observed but not understood |

> **About the examples.** Every frame in this document is built on a made-up network:
> home ID **`C0FFEE01`** and network key **`00 11 22 33 44 55 66 77 88 99 AA BB CC DD EE FF`**.
> The checksums and MACs are computed correctly for that home ID and key, so the examples can
> be used as test vectors. A real installation has its own home ID and its own key (section 8).
>
> The example installation has the CC as node 1 and four rooms:
>
> | room | FT | RS |
> |---|---|---|
> | Room A | 2 | 3 |
> | Room B | 4 | 5, later re-included as 12 |
> | Room C | 6 | 7 |
> | Room D | 8 | 9 |

---

## 1. System architecture

A DEVIlink installation is a star around the **Central Controller (CC)**. The CC is node 1 and
the Z-Wave primary controller. Each room has **two** devices:

| device | role |
|---|---|
| **FT**, DEVIlink Floor Thermostat | mains powered. Has the floor temperature sensor and the relay, and drives the floor heating cable |
| **RS**, DEVIlink Room Sensor | battery powered, on the wall. Has the room air temperature sensor, a small display and up/down buttons |

The two devices in a room **never talk to each other**. All traffic is between the CC and one
device. All of the control logic is in the CC:

- it stores every room's setpoint, schedule and on/off state;
- it runs the control loop that turns a temperature error into a heat demand figure;
- it stores the minimum floor temperatures and folds them into that calculation.

The RS can push a new user setpoint up, but the CC holds the authoritative copy. The FT is
told how much heat to produce and reports temperatures back; it decides nothing.

**What is transmitted, and what stays inside the CC.** A value goes on the air only if a device
needs it to do its own job.

- **Served to the RS**, so it can show, limit or lock the local setpoint:
  - the current setpoint (`0x0301`);
  - the min/max setpoint limits (`0x0302`/`0x0303`);
  - the lock state (`0x03F0`), which freezes the buttons and shows a lock icon;
  - the off flag (`0x7003 = 0x0100`).

  A "disallow off" permission is **not** transmitted: the CC enforces it itself and the RS
  never sees it. A full lock does have to be transmitted, so that the RS can freeze its buttons.
- **Served to the FT**: only the heat demand (`0x701F`), plus a fixed configuration block.
- **Never transmitted**:
  - the weekly schedule;
  - the comfort and economy temperatures;
  - the away temperature and its time window;
  - the mode holds (comfort, away, frost);
  - the minimum floor temperature;
  - the clock.

**"Served" means answering reads, not writing.** The RS polls the CC and reads these registers;
the CC does not push them. `0x0301` is only ever written by an RS (a button press), never by
the CC. `0x0302`, `0x0303` and `0x0305`–`0x0307` are never written by anyone over the air; they
only appear in read responses.

**Consequence for a replacement controller.** There is no "set temperature" command to an FT.
A replacement CC has to implement all of these itself:

- the schedule and the setpoint store;
- the comfort, economy and away temperatures;
- the floor minimums and the on/off state;
- the control loop, writing a demand value to each FT;
- answers to each RS's reads of its setpoint and limits.

## 2. Radio and link layer

- 868.42 MHz (EU), **40 kbps**. Inclusion runs at 9.6 kbps (section 8.4).
- Classic Z-Wave framing, with no S0/S2 security, and ordinary Z-Wave routing, ACKs and repeaters.
- The CC is node 1. Mains-powered FTs act as repeaters for distant battery RS units.
- The CC's radio is a Zensys **ZM2102** (200-series) module. The proprietary part of the protocol
  lives entirely inside the application payload.

### 2.1 Frames and checksum - **confirmed**

The frame layout, length byte, routing header and addressing are standard Z-Wave (ITU-T G.9959
Annex A):

```
home(4)  src  p1  p2  len  dst  [routing header]  payload…  cks
```

| field | meaning |
|---|---|
| `p1` | bit 7 routed, bit 6 ACK requested, low nibble header type (1 = singlecast, 3 = ACK) |
| `p2` | low nibble = MAC sequence number |
| `len` | total frame length in bytes, counted from the first home-ID byte, including `cks` |
| `cks` | `0xFF XOR` every preceding byte (the standard Z-Wave checksum) |

The checksum is the standard one. Frames built with seed `0xFF` were accepted by the real
devices, and captured frames rebuild byte for byte from their own fields.

Example: the CC's routine status read of FT 2 (registers `0x03F0` and `0x7019`), and the reply:

```
1 -> 2  c0 ff ee 01 01 41 01 1b 02 91 00 02 10 0a 10 0c 00 20 03 f0 70 19 6e 42 d5 64 c5
2 -> 1  c0 ff ee 01 02 03 01 0a 01 24                               MAC ACK, seq 1 echoed
2 -> 1  c0 ff ee 01 02 41 07 1a 01 91 00 02 10 09 08 0d 00 00 00 00 00 2a b2 17 a0 d0
1 -> 2  c0 ff ee 01 01 03 07 0a 02 22                               MAC ACK, seq 7 echoed
```

**Sniffer caveat: check the home ID your sniffer reports.** The original Suphacap sniffer, on
firmware 1.0.3 (used for the captures behind this document), **deliberately misreports the home
ID**. It logs a frame sent with home ID `DEADBEEF` as `DEEDFEEF`, while every other byte of the
frame is logged correctly. Newer Suphacap firmware removes this limitation and reports the real
home ID.

With the older firmware, the logged frame is not the frame that was sent:
- **The checksum looks wrong.** The checksum byte it shows was computed over the *real* home ID,
  so checking the logged bytes gives an apparently non-standard checksum seed. Replace the logged
  home ID with the real one before checking.
- **Don't take the home ID from the log.** A controller or transmitter set up with the logged
  value talks to a network that doesn't exist, and gets no answers. Get the real home ID from
  a receiver that reports it unaltered.
- **ACK sequence numbers can be wrong too.** The same sniffer also often shows an ACK's sequence
  number as one higher than the frame it answers (section 2.4).

### 2.2 A raw transceiver can be node 1 - **confirmed**

With the original CC unplugged, a CC1101 transceiver sending as node 1 was accepted by the
installation at both the link layer and the DEVIlink layer. It built frames with the real
home ID, the `0xFF` checksum and a MAC computed locally with the network key. It read FTs:

- directly;
- through one repeater;
- through two repeaters, over routes it had learned itself.

The FTs ACKed, answered with valid MACs, and accepted its ACKs: none resent. It also acted as a
routing destination for a sleeping RS (routed ACK, below). **No part of the protocol needs the
original CC's hardware.**

See `cc1101-zwave-phy.md` for the CC1101 PHY configuration.

**Frequency offsets.** The nodes do not transmit exactly on 868.42 MHz. Measured with one
CC1101, the CC sat about −11 kHz off, and the other nodes spread from about −10 to +8 kHz.
A 40 kbps ±20 kHz signal that far off centre loses one edge in a 101.6 kHz receive filter.
Widening the filter to **135 kHz** raised the clean-frame rate from about 70 % to 98 %.

### 2.3 MAC-layer rules (G.9959 A.4) - **confirmed on air**

| rule | clause | value |
|---|---|---|
| ACK a singlecast that has `ACK Req` set; never a broadcast or multicast | A.4.4.1.3–4 | header type 3, 10 bytes |
| an ACK **echoes** the frame's sequence number | A.4.2.3.7 | the CC and every node do (2.4) |
| sequence number when sending | A.4.2.3.7 | 1..15, wrapping 15 → 1, the same on every retry |
| no ACK sooner than | Table A.27 | 1 ms. The CC's ACKs start about 2 ms after the frame; 1.0 ms is accepted |
| ACK wait, at least | Table A.47 | 1 ms + 248 bits ≈ 7.2 ms at 40 kbps |
| retries, then random backoff | Tables A.47–48 | 2 retries (3 sends), 10–40 ms backoff |
| clear channel before sending | A.3.1.9, Table A.49 | −80 dBm; give up after 1100 ms |
| preamble | Table A.10 | ≥ 10 bytes at R2 |

### 2.4 ACK sequence numbers echo - **confirmed**

Every MAC ACK carries the sequence number of the frame it acknowledges, from the CC and from
every other node. A CC1101 receiver showed this for all of more than 500 ACKs, and the nodes
accept an echoing node 1.

**Sniffer caveat: ACK sequence numbers in Suphacap logs.** The original Suphacap (firmware
1.0.3) often shows an ACK with a sequence number **one higher** than the frame it answers. This
happens on every node's ACKs, and the logged checksum matches the raised number. It is an
artefact of the sniffer, not of the protocol: an independent receiver hears every ACK echo the
sequence number exactly. In Suphacap logs, pair ACKs with frames by source, destination and
order, never by sequence number.

### 2.5 Routing - **confirmed on air**

Routing is not part of G.9959; it belongs to the member-only Z-Wave Network Layer specification.
The rules below match the zwave-js `RoutedZWaveMPDU` parser and every routed frame captured.

**Routed header**, between `dst` and the payload. `dst` is always the **final** destination.

- `flags`:
  - bit 0: inbound;
  - bit 1: routed ACK;
  - bit 2: routed error;
  - bit 3: an extended header follows;
  - upper nibble: the failed hop, on an error.
- `hops`: number of repeaters (1–4) in the upper nibble, hop index in the lower.
- `route`: the repeaters, **always in original source → destination order**, also in inbound frames.

**The hop index names the route position that receives this copy.**
- Outbound (data): it runs 0 … n, where n is the final destination.
- Inbound (a routed ACK or error travelling back, with `src` = the original destination): it runs
  n−1 … 0, then `F` for the leg into the original source.

The rules:
- **Routed data never sets `ACK Req`** (`p1 = 0x81` on every leg). Delivery is confirmed end to
  end by a **routed ACK**:
  - same sequence number and route list, `flags 0x03`;
  - `src` = the data's destination;
  - 25–32 ms with one repeater.
- **The routed ACK's last leg, into the original source, asks for a MAC ACK** (`p1 = 0xC1`).
  Its earlier legs don't. Routed errors follow the same pattern.
- A repeater that cannot reach the next hop sends a **routed error** (`flags 0x?5`, failed hop in
  the upper nibble). It starts from the repeater's own position in the route.
- On a routed error the CC tries another route about 110 ms later. It repeats unanswered routed
  data several times on the same route before moving on.

Example: the CC reads FT 8 through repeater 2, and FT 8's answer comes back the same way.

```
1 -> 8 via 2  hop 0  (1 => 2)  c0 ff ee 01 01 81 04 1e 08 00 10 02 91 00 02 10 0a 11 0c 00 20 03 f0 70 19 a4 80 b3 66 70
1 -> 8 via 2  hop 1  (2 => 8)  c0 ff ee 01 01 81 04 1e 08 00 11 02 91 00 02 10 0a 11 0c 00 20 03 f0 70 19 a4 80 b3 66 71
rACK 8 -> 1   hop 0  (8 => 2)  c0 ff ee 01 08 81 04 0d 01 03 10 02 bf
rACK 8 -> 1   hop F  (2 => 1)  c0 ff ee 01 08 c1 04 0d 01 03 1f 02 f0
ACK  1 -> 2                    c0 ff ee 01 01 03 04 0a 02 21        node 1 MAC-ACKs the last leg
rsp  8 -> 1   hop 0  (8 => 2)  c0 ff ee 01 08 81 09 1d 01 00 10 02 91 00 02 10 09 09 0d 00 00 00 00 2a b6 7e 01 aa 66
rsp  8 -> 1   hop 1  (2 => 1)  c0 ff ee 01 08 81 09 1d 01 00 11 02 91 00 02 10 09 09 0d 00 00 00 00 2a b6 7e 01 aa 67
rACK 1 -> 8   hop 0  (1 => 2)  c0 ff ee 01 01 81 09 0d 08 03 10 02 b2
rACK 1 -> 8   hop F  (2 => 8)  c0 ff ee 01 01 c1 09 0d 08 03 1f 02 fd
```

An FT answers over the **reverse** of the route it was asked on. With two repeaters (`via 4,2`)
the answer comes back `via 2,4`, so node 1 never has to tell an FT a route. A typical
two-hop exchange as heard:

```
  +0 ms  data  1->8 via 4,2  hop 0   1 => 4
 +21 ms  data  1->8 via 4,2  hop 1   4 => 2
 +32 ms  data  1->8 via 4,2  hop 2   2 => 8
 +39 ms  rACK  8->1 via 4,2  hop 1   8 => 2
 +46 ms  rACK  8->1 via 4,2  hop 0   2 => 4
 +58 ms  rACK  8->1 via 4,2  hop F   4 => 1   (ACK Req; node 1 MAC-ACKs node 4)
+270 ms  rsp   8->1 via 2,4  …       the reply, routed back
```

**Route discovery.**
- **No explorer frames** are used on this network: none appear in any capture, including during
  failed routes and controller outages.
- **Node 1 is never a repeater**: no route in any capture names it.
- The CC finds routes by **trying FTs as repeaters**: each FT alone, then pairs. It keeps the
  route that works.
- Each RS uses the return routes the CC assigned to it (section 9.2).

**What a replacement node 1 has to do:**
- MAC-ACK what is addressed to it.
- Routed-ACK routed data that reaches it, sending the routed ACK back over the same route list,
  starting at hop n−1.
- MAC-ACK the last leg of routed ACKs and routed errors.
- Choose routes and fall back between them.
- Accept a routed ACK or routed error **at any time until it gives up** on a frame, including
  while a resend of its own is waiting for a clear channel, and then drop that queued resend.
  A repeater may resend the routed ACK late, after the source's ACK timer has expired.

### 2.6 A `src` of 1 does not prove the CC transmitted - **confirmed**

A routed frame carries its **originator** in `src`, not the node that physically sent it. A
repeater relaying for the CC, or answering at the protocol level on its behalf, therefore shows
up as traffic *from* node 1. With the CC powered off for over two hours, frames with `src = 1`
kept appearing. Every one was routed, and none carried an application payload.

**The CC has transmitted only if a frame from it carries a DEVIlink payload** (`91 00 02 …`).

## 3. Encapsulation

Every DEVIlink message is carried in Z-Wave command class **`0x91`
(COMMAND_CLASS_MANUFACTURER_PROPRIETARY)** with the Danfoss manufacturer ID **`0x0002`**:

```
91 00 02 <sub-protocol> …
```

The first byte after `91 00 02` selects a sub-protocol:

| sub-protocol | direction | purpose |
|---|---|---|
| `0x10` | both | register read/write (section 4), the main protocol |
| `0x50` | CC → RS | a register response with the same layout as `0x10`, meaning "stay awake, more is coming" (section 5.4) |
| `0x80` | inclusion | security exchange, including distribution of the network key (section 8.4) |
| `0x90` | setup and removal | short MAC-protected frames at the end of a setup that did not complete, and to a device being removed (section 8.4). Not decoded |

**The same protocol runs across the Danfoss Link family - confirmed.** An independent project
for Danfoss Link radiator thermostats on a Link CC Mk IV (firmware 4.2.1797),
[den200/heltec-danfoss-link](https://github.com/den200/heltec-danfoss-link), later found the same
encapsulation, the same MAC algorithm (recovered independently, by testing cipher families
against the captured key) and the same key distribution. Its published frames also follow the
PDU rules of section 4: the same `SEQ` bands, `FLAG` ids and `NRW` layout, parsing with no
leftover bytes. What differs is the register set. Radiator thermostats use partly different
registers, and the same register id can have a different width on a different device type. The
registers and conversations in sections 5-7 are DEVIlink's.

## 4. PDU structure - **confirmed**

```
10  LEN  SEQ  TYPE  FLAG  NRW  <ids>…  <write values>…  <MAC:4>
```

| field | size | meaning |
|---|---|---|
| `10` | 1 | sub-protocol, start of the PDU |
| `LEN` | 1 | length counted **from the `10` byte**, excluding the 4-byte MAC |
| `SEQ` | 1 | `0x10`–`0x17` on requests, `0x08`–`0x0F` on responses. A response repeats the low 3 bits of its request's SEQ |
| `TYPE` | 1 | `0x0C` = request, `0x0D` = response |
| `FLAG` | 1 | on a request: **the requester's internal id**. On a response: `0x00`, or `0x01` for a refused request |
| `NRW` | 1 | requests only. **High nibble = number of registers read, low nibble = number written** |
| ids | 2 each | register ids, big-endian: the written ones first, then the ones being read |
| values | varies | values for the written registers only, in id order, each as wide as its register |
| MAC | 4 | XTEA-CBC-MAC over `10 … values` (section 8) |

### Rules

- Each register has a fixed width (section 7).
- A response contains **only the values of the registers that were read**, concatenated in the
  request's order, with no ids.
- A request that only writes gets an **empty** response: `10 05 SEQ 0D 00` plus the MAC. That
  is `LEN` = 5 with **no `NRW` byte**, because only requests carry one. A parser that requires
  `LEN` ≥ 6 rejects every one of these.
- Either side can start a request. The CC polls the FTs; the RS units poll the CC.
- Long captures parse with no leftover bytes. Every frame that failed to parse also failed its
  MAC, so all of them were corrupted frames.

### `FLAG` - **confirmed**

In a request, `FLAG` is the **requester's own id in the CC's device table**. Responses carry
`0x00`, except a refusal (below).

- The CC's requests carry `0x00`. Anything that stands in for the CC must send `0x00`.
- FTs never start requests, so an FT's own id is never seen on the air.
- Each RS sends one fixed value in all of its requests.

The id is usually `node − 1`: RS 3 sends `0x02`, RS 7 sends `0x06`. It is a separate counter
that only happens to track node ids, as two cases show:

- **Ids can skip.** If a Z-Wave node id is never assigned, for example because an inclusion was
  aborted, the internal id does not advance with it. From then on the internal id lags.
- **The id survives re-inclusion.** When the RS that was node 5 is excluded and added again, Z-Wave
  gives it a new node id, for example 12. The CC keeps the device's old slot, so node 12 sends
  `FLAG 0x04`.

A replacement controller must therefore keep its own id table rather than computing
`node − 1`. It must also keep a device's id when the device is re-added. For a sniffer, a
`FLAG` that does not equal `src − 1` shows that the device was re-included or that ids were
skipped.

**`FLAG 0x01` in a response is a refusal** (meaning *inferred*). On a Danfoss Link installation
(section 3), a device that had been deleted from the CC's device table kept sending its normal
requests. The CC answered every one with `10 05 SEQ 0D 01`: an empty response with `FLAG 0x01`,
even to requests that read registers. It has not been seen on DEVIlink, where every requester was
known to the CC. A matcher that checks response widths (below) must take this as a refusal, not
discard it as a mismatch.

### Verify the MAC first

The Z-Wave checksum is one XOR byte, so about **1 in 256** corrupted frames passes it and arrives
looking valid. In long captures that is roughly one an hour. The damage is silent: room
temperatures of 77.55 °C or 1.76 °C, or bit-flipped copies of normal reports.

**Check the MAC (section 8) on every frame before trusting any value in it**, and before pairing
requests with responses, so that a corrupt request never enters the pending table. Add a range
check on top as well (section 7, sentinels).

### Pairing a response with its request

A response carries **only values, no ids**, so it means nothing until it is matched to the
request that asked for it. Matching on the node pair alone corrupts the data.

- **Match on the SEQ echo**: the low 3 bits of the response's `SEQ` equal those of its request.
- **Check the width**: the response must be exactly as long as the sum of the widths of the
  registers that were read. If it is not, the pairing is wrong; discard it.

The trap: the CC polls each FT with **two exchanges back to back** (section 5.1). If the sniffer
misses the second request, a matcher that pairs by node pair alone hands the second response to
the first request and decodes a floor temperature of **0.00 °C**.

### A routed frame is heard twice

A frame routed through a repeater goes on the air once per leg. A sniffer that hears both legs
gets two copies that differ only in the hop nibble and therefore in the checksum (the `rsp`
lines in section 2.5). The second copy of a request harmlessly replaces its own pending entry.
The second copy of a **response** finds its request already used up, and shows up as an
unpaired response. Drop the repeat before pairing: it is the same frame apart from the hop
nibble, within a few hundred milliseconds. The destination only ever receives the final leg.

### Recovering a response whose request was missed

Discarding every unmatched response wastes data where the width allows only one reading. The
RS's full 15-register read-block (section 5.2) is such a case: `LEN = 0x22`, always the same
register set. An unpaired `LEN = 0x22` response from the CC to an RS can be decoded against
that fixed order.

This matters because a sniffer near the CC hears the CC's loud reply and often misses the
distant RS's quiet request. Decode orphans only where the width allows a single reading, and
never guess a register order just because it fits.

### Worked examples

**RS 3 reads the full block from the CC** (`NRW = 0xF0`: 15 reads, no writes; `FLAG 0x02` = RS 3):

```
10 24 15 0c 02 f0  7001 7003 03f0 7100 0323 0326 0327
                   0301 0302 0303 0304 0305 0306 0307 0325          MAC 4c 85 88 7d
```

The whole frame:
```
c0 ff ee 01 03 41 02 35 01 91 00 02 10 24 15 0c 02 f0 70 01 70 03 03 f0 71 00 03 23 03 26 03 27
03 01 03 02 03 03 03 04 03 05 03 06 03 07 03 25 4c 85 88 7d af
```

**The CC's response** (SEQ `0x0D` echoes `0x15`; `FLAG 0x00`):

```
10 22 0d 0d 00  01 0000 0000 0000 0028 0000 0000
                0866 02bc 0dac 08c0 0866 02bc 0dac 0032             MAC 47 7b f0 5c
```

This decodes as: room on, unlocked, setpoint 21.50 °C, limits 7.00–35.00 °C, floor 22.40 °C,
the same three values repeated (the second bank), and step 0.50 °C.

**RS 3 pushes a button press** (`NRW = 0x83`: 8 reads, 3 writes):

```
10 21 16 0c 02 83  0301 0300 030f  7001 7003 03f0 7100 0323 0326 0327 0304
                   0898 0859 52                                     MAC 1c 56 62 20
```

This writes setpoint **22.00 °C**, measured air temperature 21.37 °C and battery 82 %, and reads
back the 8-register state.

**A write-only request and its empty response** (the boot write of section 5.3):

```
CC -> RS   10 0e 12 0c 00 02  0320 0321  0708 012c                  MAC b9 05 4f 97
RS -> CC   10 05 0a 0d 00                                           MAC 9c 65 f5 95
```

## 5. Conversations

### 5.1 CC → FT, every 4 minutes - **confirmed**

Two exchanges back to back in each FT's slot:

1. A write of a fixed 9- or 10-register configuration block, with a read of `0x0304` (floor
   temperature) appended. Every value in the block is **the same for every FT except
   `0x701F`**, the heat demand.
2. A read of `0x03F0` and `0x7019`.

Both go to the same node within a second. Match their responses by SEQ (section 4).

A setpoint change at an RS also triggers an immediate out-of-band push to that room's FT
(section 6.2). Those pushes are write-only, carry `0x7021`, and have no `0x0304` read.

### 5.2 RS → CC - **confirmed**

The RS calls the CC; the CC can only answer. A battery RS is reachable only for a moment after
it transmits. Over a long capture, CC → RS frames followed that RS's own frame by a median of
about 0.1 s. An RS sends two request shapes:

| shape | contents | when |
|---|---|---|
| `2w/8r` | writes `0x0300` (air temperature) and `0x030F` (battery); reads `7001 7003 03F0 7100 0323 0326 0327 0304` | the routine report, at the interval the CC has set (below) |
| `0w/15r` | reads all of those **plus `0301 0302 0303 0305 0306 0307 0325`** | display refresh only: after a button press, or after the CC changes the room's state (on/off, a hold) |

A setpoint change at the buttons is sent as a third shape: the `2w/8r` request with `0x0301`
added as a third write (section 4, worked examples).

Routine report from RS 3, and the CC's answer:

```
RS -> CC   10 1d 17 0c 02 82  0300 030f 7001 7003 03f0 7100 0323 0326 0327 0304  0859 52   MAC 1b 76 aa d9
CC -> RS   10 14 0f 0d 00  01 0000 0000 0000 0028 0000 0000 08c0                         MAC 0f e3 11 c9
```

**The setpoint is rarely on the air** (section 10.3). `0x0301` only travels in an RS write or
in the `0w/15r` block. A room nobody touches can go a whole day without sending either.

#### When an RS reports

The CC sets it, with two registers that it writes to every RS at boot (section 5.3). Both are in
**seconds**:

| register | at boot | meaning | status |
|---|---|---|---|
| `0x0320` | 1800 (`0x0708`) | **report interval**: the RS reports this long after its last report | **confirmed** |
| `0x0321` | 300 (`0x012C`) | **measuring interval**: in between, the RS checks this often, and reports early if its air has moved **0.20 °C or more**, up or down, since its last report | *inferred* |

So an RS reports every 30 minutes, and up to every 5 minutes while the air in its room is
changing, for example after a window is opened. An early report starts both intervals again.

**Evidence for `0x0320`.** Once, a CC wrote short intervals to all but one of its RS units, a
different one to each, with `0x0321` always one higher. They kept them for more than a day, until
the CC restarted and wrote 1800/300 again:

| `0x0320` written | the RS then polled every |
|---|---|
| 67 | 78 s |
| 70 | 81 s |
| 76 | 87 s |
| 80 | 91 s |
| 85 | 96 s |
| 92 | 103 s |
| 98 | 109 s |
| 114 | 125 s |
| 115 | 126 s |
| 1800 | 1800 s |

The short ones are each **11 s longer** than the value, in 99 % of more than 5,000 polls. Those RS
units were answered with `0x50`, and the one on 1800 with `0x10`. While the CC was switched off and
nothing answered them, the same units polled only 1–4 s over their value. *Inferred*: after a `0x50`
answer an RS keeps listening for about 11 s (5.4), and only then sleeps for the interval. Why the
CC wrote the short intervals is not known. It happened around the time a device was added.

**Evidence for `0x0321` and the 0.20 °C.** With 1800/300, 97–99 % of the gaps of up to 30 minutes
are a whole number of 5 minutes to within 1 s, most of them to 0.1 s. In a log of more than 9,000
reports, about 4 % came early, and all but one of those after a change of at least 0.20 °C, often
exactly that. The change counts from the last report, not from the last check, so a slow drift is
reported after 10 to 25 minutes. The same pattern shows with the original CC and with a replacement
controller. It is only *inferred* because `0x0321` has not been seen with another value that could
take effect: when it was above `0x0320`, the report always came first.

**For a replacement controller:**
- write both registers at boot, as the CC does. An RS keeps its values while the CC is away;
- treat each reading as valid until the next one arrives. With 1800/300, an RS that is silent has
  air within 0.20 °C of its last report, as of its last check. Only after 30 minutes without a
  report is something wrong;
- a shorter `0x0321` should give faster notice of a change, at the cost of battery. This is
  untested.

A sniffer that misses reports sees gaps of 60 or 90 minutes, which can make the interval look
longer than it is.

An RS whose CC does not answer **retries hard**, sending about three times as many requests as
before, which costs battery (section 9).

### 5.3 Boot - **confirmed**

A cold boot of the CC takes about 3–4 minutes. During that time the application sends nothing
and answers no RS poll, although the Z-Wave chip already answers link-layer traffic. Then:

**The FT walk** goes through the FTs in a fixed order, the same on every boot. It takes ~1.5 s
per FT and sends four exchanges to each:

1. `NRW=0x0A`: the config block plus `0x7021=1` and `0x7105=1`, with demand `0x701F=0`
2. `NRW=0x30`: reads `0x0304, 0x03F0, 0x7019`
3. `NRW=0x19`: the normal config block with the **computed** demand, plus a read of `0x0304`.
   Most rooms still get 0 here, because the CC has no air reading yet
4. `NRW=0x20`: the normal status read of `0x03F0, 0x7019`

So each FT is zeroed and read back, then given a full normal slot, within the same second.

**The RS round** starts after the walk. At each RS's next poll the CC answers with sub-protocol
`0x50` instead of `0x10`, which keeps the RS listening (5.4). About 100 ms later it writes
`0x0320 = 0x0708` and `0x0321 = 0x012C`, its report interval of 1800 s and measuring interval of
300 s (section 5.2), and the RS sends the empty "done" response. Every RS
gets this once per boot. After that the CC answers with `0x10` again. The round takes 1–10
minutes, because it waits for the polls.

**The `0x7019` sweep** comes about 4 minutes after the walk, and then **every 4 hours**, anchored
on the boot. For each FT the CC sends the config block with `0x7019=0` written in place of
`0x7021`/`0x7105` (`NRW=0x09`), then `NRW=0x31`, which writes `0x7105=1` and reads
`0x0304, 0x03F0, 0x7019`. Since the sweep is anchored on the boot, its timing shows when the CC
last restarted.

**A boot does not redistribute the key.** The whole boot burst is ordinary register I/O. Only a
new inclusion sends the key (section 8.4).

### 5.4 The `0x50` answer - **confirmed** (meaning *inferred*)

`0x50` is a **register response**. It has the same layout as a `0x10` response
(`LEN SEQ 0D 00 <values>`) and it answers the RS's routine `2w/8r` request with the same eight
values:

```
CC -> RS   50 14 0f 0d 00  01 0000 0000 0000 0028 0000 0000 08c0   MAC 73 cd 3c cd
```

In this answer:
- byte 6 (counting the `50` as byte 0) is the high byte of `0x7003`, the **off flag**;
- byte 9 is the low byte of `0x03F0`, the **hold/lock value**;
- the last two bytes are `0x0304`, the room's **floor** temperature, which the CC passes on from
  the FT.

**It means "stay awake, more is coming".** After a `0x10` answer the RS goes back to sleep
immediately; a request sent 5 ms later is not even MAC-ACKed. After a `0x50` answer it keeps
listening, *inferred* for about 11 s (5.2), and a request about 100 ms later gets a reply. The CC
uses `0x50` when it has something more for that RS, as in the boot round.

For more than a day a CC answered with `0x50` every RS that it had put on a short report
interval (5.2), and with `0x10` the one that it had not. Why it did this is not known. Either
way, the values are what count: `0x7003` and `0x03F0` give the room's state, whichever
sub-protocol carries them.

### 5.5 Manual holds: comfort, away, frost - **confirmed**

`0x03F0` (byte 9 of a `0x50` answer) is the **manual-hold / lock** value:

| `0x03F0` | meaning | RS |
|---|---|---|
| `0` | following the schedule | normal, buttons work |
| `1` | locked by the CC's "disable RS" setting | lock icon, buttons frozen |
| `2` | a manual hold is active (comfort, away or frost) | lock icon, buttons frozen |

All holds use the same value `2`. What differs between them is the CC's **internal target
temperature**, which is never transmitted:

| mode | internal target | user configuration |
|---|---|---|
| schedule | comfort periods = setpoint, economy = a setback below it | - |
| **comfort** | the room's own setpoint (`0x0301`) | none |
| **away** | a user-chosen temperature | temperature, start and end date/time |
| **frost** | 7 °C | none |

A hold only shows on the air as demand changes on the FTs and the lock value served to each RS.
A replacement controller implements a hold by choosing the internal target and serving
`0x03F0 = 2` (and `0` when it ends).

**Starting a house-wide hold.** Within about 11 s, the CC sends an out-of-band push (the config
block with `0x7021=1`) to the FT of **every room that is on**, in walk order, with demand 0.
Rooms already on frost get no push. Each push is followed by a read of `0x0304 03F0 7019`. Each
RS then turns held at its next poll. Away and comfort look the same at this point; the
temperature is only visible in later demand.

**Ending an away hold.**

- **Before the end:** a room below its own setpoint is started early, by an out-of-band push at
  its full normal-mode demand, while its RS still shows held. The lead seen was about **4.6 h
  per °C short** (two rooms measured, *inferred*). It was not enough to reach the setpoint by
  the end.
- **At the end:** every room that is on gets a push in its own slot of the 4-minute cycle, so
  the walk takes about 2.5 minutes. The RSs turn unheld at their next polls.
- **The CC keeps each room's integral term through the hold** (section 6.1). The early-start
  demand was the proportional term plus the value the room had held before the away.
- **The floor minimum is suspended while a hold is active.**

### 5.6 Heat off vs frost protection - **confirmed**

The CC has two settings for a room that should not be heated normally. They are different states
on the air:

| | **heat off** | **frost protection** |
|---|---|---|
| what it is | room not heated at all | a manual hold with a 7 °C target |
| served `0x0301` / `0x0305` | 700 | 700, **the same, so they cannot tell the two apart** |
| `0x0302`/`0x0303` and mirrors | unchanged limits | unchanged limits |
| **`0x7003`** | **`0x0100`** | **`0x0000`** |
| **`0x03F0`** | **0** | **2** |
| demand `0x701F` | 0, even below the setpoint | 0 unless the room is below 7 °C |
| RS display | **blank**; a press lights the backlight | **7 °C and the air temperature, with the lock icon** |
| floor minimum | dropped | dropped |

The CC's answer to RS 3's `0w/15r` read in each state (floor 22.40 °C):

```
heat off  10 22 0d 0d 00  01 0100 0000 0000 0028 0000 0000 02bc 02bc 0dac 08c0 02bc 02bc 0dac 0032  MAC 9b f7 99 6c
frost     10 22 0d 0d 00  01 0000 0002 0000 0028 0000 0000 02bc 02bc 0dac 08c0 02bc 02bc 0dac 0032  MAC c5 78 e3 58
                             ^^^^ ^^^^
                           0x7003 0x03F0
```

The two states were compared on the same room a few minutes apart. The same pattern was then
seen on four different rooms, so it is not specific to one device.

- **In heat off, the RS keeps reporting** temperature and battery as usual. Its buttons still wake
  it and make it request a full read-block within seconds. They just cannot change the
  setpoint (no `0x0301` write). Pressing a button is therefore the practical way to **force a
  read-block**.
- **The user's setpoint is kept through either state.** While the room is off or in frost, the
  CC serves 7.00 °C. In the first read-block after the room is switched back on, the CC serves
  the remembered setpoint again. A replacement controller must store it per room through these
  states, as the CC does. Coming back from frost, every value returns symmetrically: the lock
  clears, `0x03F0` goes back to 0, and the room resumes heating.
- When leaving heat off, the CC was seen to push one brief non-zero demand, computed against the
  old setpoint, before the new state took effect. *Mechanism not proven*; a replacement
  controller should tolerate it.

## 6. Control behaviour

### 6.1 Demand - **confirmed**

Demand (`0x701F`, 0–255) is the CC's control output for each room. It is proportional to the
error, not on/off:

- a room at or above its target sits at **0**;
- about 1 °C short gave about **140**;
- **2.6 °C or more short saturates at 255**;
- the proportional gain is about **130 per °C**. Some integral action is kept per room: a room
  can hold a steady non-zero demand at its setpoint, and the CC keeps that integral through holds.

A room in heat off gets 0 **even when it is below its setpoint**. Demand 0 does not by itself
mean "this room is warm enough".

### 6.2 Latency depends on where the change is made - **confirmed**

| change made at | reaches the FT |
|---|---|
| **the RS** (buttons) | at once, out of band: **0.7–5.0 s** after the RS's write |
| **the CC** (on/off, floor minimum, switching a room on) | on that room's next 4-minute slot |

```
+0.0 s   RS -> CC   writes 0x0301 = 2700  (27.00 °C, room at 22.1)
+2.9 s   CC -> FT   writes 0x701F = 255
+31.3 s  RS -> CC   writes 0x0301 = 2100  (21.00 °C)
+32.9 s  CC -> FT   writes 0x701F = 0
```

The response is symmetric: demand drops just as fast when the setpoint is lowered. An incoming
RS frame makes the CC re-evaluate that room. A change made in the CC's own interface waits for
the room's scheduled slot. This is not about battery: FTs are mains powered and always
reachable. A replacement controller should re-evaluate a room whenever its setpoint changes.

Because the CC reacts to setpoint changes it heard, **the demand series can show setpoint changes
that the sniffer itself missed**.

### 6.3 How the FT uses demand: a 20-minute relay cycle - **confirmed**

The FT's relay switches the whole cable on or off. Demand sets how long it is on in each period.
This was measured on a house meter's per-phase currents in 30 s samples, after a per-room power
test:

- **255 = on continuously; 0 = off.**
- **Anything in between: on at the start of a fixed 20-minute period, for demand/255 of it.**
  For example, demand 107 gave 8–8.5 minutes on in every period, against 8.4 expected. Demands
  from 34 to 76 on three rooms gave matching on-times.
- **The period runs on the FT's own clock.** Writes don't restart it; it kept its grid across a
  controller reboot. Different FTs' periods are offset from each other (by 1.5 minutes in the
  three measured). Why is not known.
- **A change from or to 0 acts at once**, in the middle of a period. Whether a change between two
  non-zero demands acts mid-period has not been measured.
- The FT's red LED shows that the relay is driven, not that the cable draws current.
- **Consequence:** a heating room puts its whole cable load on its phase for part of every
  period. A fuse budget has to count full wattages, not demand × wattage.

### 6.4 Minimum floor temperature - **confirmed**

The floor minimum is **CC-internal**. The FT configuration block is byte-identical on every FT,
whatever its room's minimum. The CC reads the floor temperature (`0x0304`) and raises demand to
keep the floor above the minimum. Setting a minimum above the current floor temperature produced
demand on the next cycle; removing it returned the demand to 0. Nothing about the setting
appeared on the air.

- **The minimum applies only in normal operation.** Heat off and frost protection both drop it,
  and so does a manual hold. This was tested on one room with its floor below its minimum
  throughout:

  | state | demand |
  |---|---|
  | on | ~55, driven by the minimum |
  | heat off | 0 |
  | frost | 0, 0, 0 |
  | on again | non-zero again at once |

- **There is no setting that stops room heating but keeps floor protection.** To get that, leave
  the room on with a low setpoint and let the minimum do the work.
- A replacement controller must store and apply the floor minimums itself, or floors that rely
  on them will go cold.

## 7. Register map

Temperatures are **signed 16-bit, big-endian, in 1/100 °C** (`0x08CA` = 2250 = 22.50 °C). The
widths are confirmed by parsing long captures with no leftover bytes.

**Sentinels.** A MAC-valid frame does not guarantee a real measurement. Each unit reports its
limits as `0x0302 = 700` and `0x0303 = 3500`. **Treat any temperature outside 7.00–35.00 °C as a
sentinel.** An RS being re-included, or one reporting during a CC reboot, was seen sending
`0x0300 = 7755` (77.55 °C) with battery `0`, between normal readings.

### 7.1 Room / RS registers

| id | width | meaning | status |
|---|---|---|---|
| `0x0300` | 2 | room air temperature measured by the RS (`7755` = sentinel, see above) | **confirmed** |
| `0x0301` | 2 | **setpoint**. Written only by the RS, for a button press. The CC never writes it; it serves it when the RS reads it. 700 while the room is off or in frost | **confirmed** |
| `0x0302` | 2 | **minimum setpoint limit**, per room, user-configurable (default 7.00 °C). The RS enforces it on its buttons | **confirmed** |
| `0x0303` | 2 | **maximum setpoint limit**, per room, user-configurable (default 35.00 °C) | **confirmed** |
| `0x0304` | 2 | **floor temperature**, in both directions: reported by the FT, and passed on by the CC to the RS. Served values always follow that room's FT reading, never the RS's air temperature | **confirmed** |
| `0x0305` | 2 | second copy of `0x0301`; read-only, never seen to differ | **confirmed** |
| `0x0306` | 2 | second copy of `0x0302`; read-only, never seen to differ | **confirmed** |
| `0x0307` | 2 | second copy of `0x0303`; read-only, never seen to differ | **confirmed** |
| `0x030F` | 1 | battery percent (observed 64–100; `0` only alongside the `0x0300` sentinel) | *inferred* |
| `0x0320` | 2 | **RS report interval, seconds** (section 5.2). Written to every RS at boot as 1800 (`0x0708`) | **confirmed** |
| `0x0321` | 2 | **RS measuring interval, seconds** (section 5.2): how often it checks for a change of 0.20 °C, which it reports early. Written to every RS at boot as 300 (`0x012C`) | *inferred* |
| `0x0322` | 2 | read by RS units alongside `0x0320`; no answer from the CC captured | unknown |
| `0x0323` | 2 | always 40 | unknown |
| `0x0324` | 2 | read by RS units alongside `0x0320`; no answer from the CC captured | unknown |
| `0x0325` | 2 | always 50 = **0.50 °C**. One button press moves `0x0301` by 50, and every setpoint change seen is a multiple of 50 | step **confirmed**; that this register sets it *inferred* |
| `0x0326` | 2 | always 0 | unknown |
| `0x0327` | 2 | always 0 | unknown |
| `0x03F0` | 2 | **lock / hold**: `0` unlocked, `1` locked by the CC's "disable RS", `2` manual hold (comfort, away, frost). 1 and 2 both show the lock icon and freeze the buttons; the room keeps heating | **confirmed** |

**The second bank `0x0305`–`0x0307`.** The block reads `0301 0302 0303 0304 | 0305 0306 0307`:
the {setpoint, min, max} group, a temperature, then the group again. The two banks have never
differed, including through a live change of the limits, which moved both banks in the same
frame. They are **not** protection against corrupted frames:
- they are absent from the only frame that changes a setpoint (the RS's write);
- the MAC already protects every frame far better.

The off and frost states, and an off → on switch, moved both banks together, which argues
against a "configured vs effective" split. What the second bank is for is still open
(section 11).

### 7.2 FT / configuration registers

| id | width | meaning | status |
|---|---|---|---|
| `0x7001` | 1 | always 1 | unknown |
| `0x7003` | 2 | `0x0000` room on, `0x0100` room **heat off**. The byte boundary against `0x7001` is not proven | *inferred* |
| `0x7014` | 1 | always 20 | unknown |
| `0x7015` | 2 | always 32741 (`0x7FE5`) | unknown |
| `0x7016` | 2 | always 0 | unknown |
| `0x7017` | 2 | always 10080 = minutes in a week; a constant, not schedule data | *inferred* |
| `0x7018` | 2 | always 0 | unknown |
| `0x7019` | 2 | read from FTs. 0 on idle rooms, rises with demand; possibly relay duty. Zeroed by the 4-hourly sweep | *inferred* |
| `0x701B` | 1 | always 24 | unknown |
| `0x701F` | 1 | **heat demand, 0–255**: the CC's control output for the room (section 6) | **confirmed** |
| `0x7020` | 2 | always 3500 = 35.00 °C, a maximum | *inferred* |
| `0x7021` | 1 | always 1. Present in out-of-band pushes and the boot walk | unknown |
| `0x7100` | 2 | always 0 | unknown |
| `0x7105` | 1 | always 1 | unknown |

## 8. The message authentication code - **confirmed**

The 4 bytes at the end of every PDU are a keyed MAC, not a checksum. Every CRC-16/32 variant,
the affine CRC family, Adler, Fletcher, plain sums and truncated common hashes were ruled out
from captures. The algorithm was then recovered from the CC firmware, where it is implemented
in `HECTArch.dll`, DEVI's "HECT" transport over Z-Wave. Frames that fail the check are dropped
with a "MAC mismatch" log message.

### 8.1 Algorithm: XTEA-CBC-MAC

- **Block cipher: XTEA**, 32 rounds, delta `0x9E3779B9`, 128-bit key.
- **Mode: CBC-MAC**, IV = 0: `V = XTEA(V XOR P, key)` for each 8-byte block.
- **Padding:** if the body is not a multiple of 8 bytes, append `0x80` then `0x00…` up to the
  next 8-byte boundary. **If it is already a multiple of 8, nothing is added.** That is unusual,
  and not full ISO/IEC 7816-4 padding.
- **Big-endian** words throughout: key, plaintext and output.
- **Output:** the **second 32-bit word** (`v1`) of the final chain value, big-endian.

```python
def xtea(v0, v1, K):                      # K = four big-endian key words
    s = 0; d = 0x9E3779B9; m = 0xFFFFFFFF
    for _ in range(32):
        v0 = (v0 + ((((v1 << 4 & m) ^ (v1 >> 5)) + v1 & m) ^ (s + K[s & 3] & m))) & m
        s  = (s + d) & m
        v1 = (v1 + ((((v0 << 4 & m) ^ (v0 >> 5)) + v0 & m) ^ (s + K[(s >> 11) & 3] & m))) & m
    return v0, v1

def mac(body, key16):                     # returns 4 bytes
    K = [int.from_bytes(key16[i:i+4], 'big') for i in range(0, 16, 4)]
    m = body
    if len(m) % 8:                        # pad only when not already aligned
        m += b'\x80'
        while len(m) % 8: m += b'\x00'
    v0 = v1 = 0
    for i in range(0, len(m), 8):
        v0 ^= int.from_bytes(m[i:i+4], 'big')
        v1 ^= int.from_bytes(m[i+4:i+8], 'big')
        v0, v1 = xtea(v0, v1, K)
    return v1.to_bytes(4, 'big')
```

`macverify.py` implements this, with no dependencies. It takes the network key as a parameter
and has no key built in:
- `mac(body, key)` computes the MAC, to verify or to sign;
- `payload(body, key)` builds the full payload `91 00 02 <body> <mac>`;
- `build_frame(payload, home_id, src, dst, seq)` and `check_frame(frame, key)` build and check
  complete Z-Wave frames, checksum included.

It also works from the command line (`mac`, `verify`, `build`). `python macverify.py selftest`
checks it against this document's examples.

### 8.2 What it covers

**The DEVIlink body only**: from the sub-protocol byte (`0x10`, `0x50` or `0x90`) up to, but
not including, the 4 MAC bytes. The `0x80` key exchange has no MAC (section 8.4). The `91 00 02`
header and the Z-Wave home ID, node ids and routing bytes are **not** covered. A corrupted
address can therefore pass the MAC; the Z-Wave checksum is the only protection the address has.

Test vector (example key `00 11 … EE FF`):

```
body  10 0a 10 0c 00 20 03 f0 70 19
MAC   6e 42 d5 64
```

### 8.3 The key

The key is a **network-wide 128-bit key**, the same for every node in an installation.

- It is **not** a fixed global constant. Every 16-byte window of the factory firmware's data was
  tested against a real MAC, with no match.
- It is **not** derived per node.
- Each installation has its own.

Once it is known, any command can be built and signed locally. Writing to real devices with a
locally computed MAC has been confirmed.

### 8.4 Key distribution: sent in clear at inclusion - **confirmed**

The CC sends the key **in clear** to a joining node, in its `ExchangeSecurity` step. This is
key distribution, not challenge-response: the node receives the key and replies `ok`. A node
with no key cannot check a MAC, so this bootstrap frame is necessarily unprotected. The exchange
uses sub-protocol `0x80`. The key follows directly after `80 04`; here it is the example key, whose
first byte happens to be `00`:

```
1  -> 12   91 00 02 80 02 10                                             begin
12 -> 1    91 00 02 80 03 00 50
1  -> 12   91 00 02 80 04 00 11 22 33 44 55 66 77 88 99 aa bb cc dd ee ff   the 16-byte network key
12 -> 1    91 00 02 80 05 00                                             ok
```

Right after the key, the node sends a request with `TYPE 0x06` (sub-protocol `0x10`,
`LEN 0x16`), and the CC answers with `TYPE 0x07` in sub-protocol `0x50`. Both carry a valid
MAC, so the node is already using the key. Neither is decoded. Danfoss Link radiator
thermostats run the same exchange.

**Sub-protocol `0x90`** carries short MAC-protected frames that are not decoded either. In a
DEVIlink and a Danfoss Link installation alike, the same sequence ended a setup that did not
complete:

1. the node sends `90 03 20`, and the CC answers `90 04 21 00`;
2. the CC's NOP probes to that node go unanswered;
3. the device is included again under the next node id. The abandoned id stays unused, which is
   one way internal ids come to skip (section 4).

On the Danfoss Link installation the CC also sent `90 03 22` to a dead device that the user was
removing.

**Capturing an inclusion therefore gives the key directly**, with no hardware teardown (the
sniffer in `reference-implementation/` does this). Two channel facts matter:

- **Z-Wave inclusion runs at 9.6 kbps.** Node-ID assignment, the new node's Node Info Frame
  (advertising classes `72 91`) and its neighbour discovery all happen there.
- **The DEVIlink secure bind runs afterwards at 40 kbps**, once the node has moved to the
  operating rate. A single-radio sniffer must be on 40 kbps to catch the key.

A CC boot does **not** resend the key (section 5.3). Reading and decoding the system needs no
key at all; the key is only needed to write.

## 9. When the CC disappears

### 9.1 No controller, no heat - **confirmed**

With the CC powered off for over two hours, no application frame of any kind reached any FT.
**The FTs stop heating; they do not keep the last demand.** A floor that had been in equilibrium
for over an hour at a steady demand drifted down during the outage, and recovered once demand
came back. A kept demand would have held it level.

- **Losing the controller means losing all heat.** The FT has no local fallback, and no runaway
  either. A watchdog on a replacement controller matters more than any "safe demand" default.
- **Floor minimums are lost with it**, since the FT knows nothing about them.
- **When the CC returns, it zeroes every FT before computing anything** (the boot walk, section
  5.3). Worth copying: push 0, then compute, rather than replay stale demand.
- **RS units retry hard** while the CC is silent, at about three times the rate they polled at
  before, which costs battery.

### 9.2 Lost-node recovery - **confirmed**

An RS that has lost the CC runs Z-Wave's own lost-node exchange, in **protocol command class
`0x01`**, not the DEVIlink payload. The RS starts it; the CC only answers. The field layouts are
as in zwave-js `ZWaveProtocolCC`. Example for RS 3, whose neighbours are nodes 1, 2, 4 and 6:

| # | dir | payload | command |
|---|---|---|---|
| 1 | 3→1 | `01 02` (no ACK Req) | RequestNodeInformationFrame. The CC never answers it |
| 2 | 3→1 | `01 16 03` | Lost(3) |
| 3 | 1→3 | `01 17 05` | AcceptLost: `05` accepted, `04` not |
| 4 | 1→3 | `01 04 01 ab` | FindNodesInRange: mask length, then a mask of nodes 1 2 4 6 8 |
| 5 | 3→1 | `01 07 00` | CommandComplete |
| 6 | 1→3 | `01 05` | GetNodesInRange |
| 7 | 3→1 | `01 06 01 2b` | RangeInfo: neighbours 1 2 4 6 |
| 8 | 1→3 | `01 14 01 00 10`, `01 14 01 11 02 08`, `01 14 01 21 04 08`, `01 14 01 31 06 08`, `01 0b 02` | 4× AssignSUCReturnRoute, TransferEnd |
| 9 | 3→1 | `01 15 01 00 00 00 00` | StaticRouteRequest(node 1) |
| 10 | 1→3 | the same four as `01 14 …`, then again as `01 0c …` (AssignReturnRoute), then `01 0b 02` | eight route frames, TransferEnd |

Then the RS goes back to its DEVIlink polls. The CC sends every frame as a singlecast with
`ACK Req`, over its usual route to the node.

- **Masks** are Z-Wave node masks: bit i of byte k is node 8k + i + 1. FindNodesInRange lists the
  listening nodes the RS should test: node 1 and the FTs, not the RS itself.
- **A route frame** is `01 14|0C <dest> <slot << 4 | repeaters> <repeaters…> <speed << 3>`. The
  CC fills the RS's four return-route slots to node 1 by a fixed rule:
  - slot 0 is direct, if node 1 is in the RS's RangeInfo;
  - the other slots get the RS's neighbours that are FTs reaching node 1 directly, in ascending
    order, one repeater each;
  - unused slots are `00 i0 08`.
- The speed is `0x10` (40k) in slot 0 and `0x08` (9.6k) in the others. One batch was seen with
  `0x10` in every slot.
- The CC runs the same FindNodesInRange / RangeInfo / AssignSUCReturnRoute sequence on FTs during
  a network update.

## 10. Working with captures

### 10.1 Node IDs are just inclusion order

Node IDs are assigned one after another as devices are included. An installer typically adds
each room's FT and then its RS, room by room, so pairs like FT 2 / RS 3 appear. **That pattern is
an artefact of the order of installation, not a protocol rule.** It breaks easily:
- two FTs can be consecutive;
- an RS can have no neighbouring FT;
- any test inclusion shifts everything after it.

Identify each device by experiment (10.6), not by its number.

**IDs are not stable across re-inclusion.** Exclude and re-add gives the device the next free
ID from an increasing counter. A replaced RS can jump from node 5 to node 12. Its old ID goes
dead, but its DEVIlink `FLAG` does not change (section 4).

### 10.2 Unassigned nodes

Once every room is mapped, check every node ID seen on the network against the map:

- **Defunct IDs** left behind by re-inclusion can still appear briefly around the change, often
  with sentinel values (section 7). After that they go silent.
- **The CC's own node table may hold stale entries.** It can list a node in FindNodesInRange
  (section 9.2) that no device ever reports as a neighbour.
- **A room that cannot respond cannot be identified.** A room in heat off, or already above its
  target, holds demand 0 whatever its RS is set to. Switch it on, or raise its setpoint well above
  the room temperature, before testing it.

### 10.3 Setpoints are only on the wire when a user presses the RS buttons

A setpoint appears in the RS's full read-block or in its write, never in the routine temperature
report. Both happen only when someone presses the RS buttons, or when the room's state changes
(switched on or off, a hold applied or removed). A room nobody touches can go for days without
its setpoint appearing.

**To read a room's stored setpoint on purpose, press its RS buttons once** and capture the
read-block that follows. This works even on a heat-off RS whose display is blank.

A setpoint can also be recovered without touching the RS, from an orphaned `LEN = 0x22` block
(section 4).

Beware that a room in heat off or frost protection is served **7.00 °C**. That value then
appears in any decoded setpoint log, but it is what the CC serves, not what the user set. The
user's setpoint reappears only when the room is switched back on (section 5.6).

A captured setpoint shows the most recent value **heard**, which may no longer be current. A
user who turns a setpoint up and back down may only be heard on the way up, and the CC's demand
response is then the only evidence of the change.

### 10.4 Capture hygiene

1. **Z-Wave's frame checksum is a single XOR byte**, so about 1 in 256 corrupted frames still
   look intact, and they produce impossible readings. **Check the MAC on every frame** before
   trusting a value (section 8).
2. **Match a response to its request by the SEQ echo and by width**, not just by node pair. The
   CC runs two exchanges per FT poll. Pairing them loosely hands the second response to the
   first request and silently gives a floor temperature of 0.00 °C (section 4).
3. **A `src` of 1 does not mean the CC transmitted.** Routed frames carry the *originator* in
   `src`, so a repeater relaying for the CC looks like CC traffic. Only a frame carrying a
   `91 00 02` payload proves the CC is alive (section 2.6).
4. **A response whose request was missed can still be decoded, if its width allows only one
   reading.** The RS's 15-register read-block (`LEN = 0x22`) always has the same register set.
   This matters most for faint RS units: the CC's reply is loud, and the RS's request is the half
   that goes missing.

**Re-inclusion and reboot artefacts.** While an RS is excluded and re-added, or while the CC
reboots, MAC-valid frames can carry sentinel values: `0x0300 = 7755` with battery 0, and odd
`0x7003` values such as `0x0109`. These appear between normal readings. Both the old and the new
node ID may be briefly live. Treat any temperature outside 7.00–35.00 °C as a sentinel.

**Where the sniffer sits decides what it hears.** Placed among the rooms, a sniffer missed most
of the CC's transmissions while hearing every thermostat clearly. Placed about a metre from the
CC, it heard the CC perfectly and lost the distant rooms. To check coverage, count the ACKs
addressed to the CC against the CC frames actually captured: every ACK proves a transmission
that should have been heard. Also keep people away from the sniffer's antenna while capturing.

**Distance is not radio path.** The node furthest away can reach the CC directly, while a nearer
one routes every frame through a repeater. Don't infer the mesh from the floor plan.

**Suphacap sniffer settings.** Serial port at 115200 8N1, firmware 1.0.3. Press `c` for the menu:
- `q1` raw frame output;
- `o1` add RSSI;
- `i1` show bad-CRC frames.

Everything except the region resets whenever the port is opened. Its home-ID and ACK-sequence
quirks are described in sections 2.1 and 2.4.

### 10.5 Floor temperature without the FT

The CC passes each room's floor temperature on to its RS, in `0x0304` of the read-block and of
every `0x50`/`0x10` routine answer. A room's floor temperature is therefore available even when
its FT's own `0x0304` replies are never heard. One FT in the reference installation never
answered a `0x0304` read in any capture, and its floor temperature was still known from its RS.
While RS units are on a short report interval (section 5.2), this channel even updates more often
than the FT's own 4-minute poll.

### 10.6 How to identify an unknown node

Change one room's setpoint by **3 °C or more at its RS**. The FT whose demand jumps belongs to
that room. If the RS's own write is captured too, it identifies the RS at the same time.

- **The CC reacts within seconds, not on the next poll**: 0.7–5 s after the RS's write, outside
  the 4-minute cycle (section 6.2). Watch the seconds right after the button press. A short
  excursion is enough: 30 seconds identifies the FT without heating the room noticeably.
- **Pick a room that can respond.** A room that is switched off, or already above its target,
  holds demand 0 whatever you do.
- **RS frames are captured less reliably than the CC's** when the sniffer sits near the CC. If
  the RS's write is missed, the CC's demand push still identifies the FT.

The sniffer in `reference-implementation/` does this by itself, and also pairs FTs with RSs by
comparing the floor temperatures each RS is served (section 10.5) with what the FTs report.

## 11. Open questions

- Which register the on/off byte belongs to: `0x7001` or `0x7003`.
- **What the second register bank `0x0305`–`0x0307` is for.**
  - **The experiment:** put one room in a **frost hold** (internal target 7 °C, far from its own
    setpoint) and press its RS buttons during the hold to capture a read-block.
  - If `0x0305` follows the hold while `0x0301` keeps the user's value, the banks are two
    different things. If both still agree, they are a true duplicate.
- The constant and unknown registers in section 7, especially `0x0322`–`0x0324`, `0x0326` and
  `0x0327`. Most are probably configuration fields.
- **Where the RS's 0.20 °C threshold comes from** (section 5.2): fixed in the RS, or one of
  `0x0322`, `0x0323` (always 40) and `0x0324`.
  - **The experiment:** let a replacement CC write or serve other values, and look at the change in
    temperature at the early reports.
- Whether an RS accepts other values of `0x0320` and `0x0321` than those seen, and what a shorter
  measuring interval costs in battery.
- Sub-protocol `0x90`, seen at the end of incomplete setups and at removal (section 8.4), and
  the `TYPE 0x06`/`0x07` exchange that follows the key.
- What makes the CC put its RS units on short report intervals, and answer them with `0x50`, for
  long periods (sections 5.2 and 5.4).
- Whether a change between two non-zero demands takes effect mid-period on the FT, and what
  offsets the FTs' 20-minute periods from each other.

## Related documents

- `devilink-cc-functional-specification.md`: what the CC does, feature by feature, as the
  requirements baseline for a replacement controller.
- `cc1101-zwave-phy.md`: receiving and transmitting DEVIlink with a CC1101 radio.
- `zpi7-replacement-cc.md`: notes on a replacement controller.
- `macverify.py`: computes and checks the MAC and builds Z-Wave frames (section 8).
- `reference-implementation/`: example code for an ESP32 with a CC1101, a passive sniffer and a
  minimal controller.

---

Copyright (c) 2026 Andreas Öhman. Licensed under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/); see `LICENSE-docs`. Quotations from Danfoss and DEVI documents remain the property of their owners.
