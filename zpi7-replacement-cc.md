# Z-Pi 7 as a replacement DEVIlink CC

What was learned about driving a Z-Pi 7 Z-Wave 700 module as a replacement for the original
DEVIlink CC. The DEVIlink protocol itself (PDU layout, register map, the XTEA-CBC-MAC) is in
`devilink-protocol-specification.md` and is not repeated here. This document is only about the
radio module and how to make it act as the CC.

**Where the Z-Pi 7 fits.** A Z-Wave Serial API module like the Z-Pi 7 is one option for a
replacement CC; a raw CC1101 transceiver (`cc1101-zwave-phy.md`) is the other. The Z-Pi 7's
strength is that its Z-Wave stack already implements the whole transmission layer: ACKs,
retries, routing and inclusion. The price is that the stack, not your code, owns that layer:

- It **ACKs every frame addressed to its node ID automatically**, and it has **no promiscuous
  mode**. It cannot run as a passive, receive-only sniffer.
- So, **unlike the CC1101, it cannot simply be switched between a passive sniffer and an active
  transmitter**. That would require flashing new firmware onto the module (section 5b).
- You still need a separate sniffer to see what actually went out on air.

**Status.** The module's identity can be rewritten offline to take over an existing network's
home ID as node 1 (section 5, route B), and it transmits on air. Full operation of the
thermostats through the Z-Pi 7 has not been demonstrated end to end; the CC1101 route was
completed first. Everything below about the module itself (capabilities, power, Serial API,
NVM backup and restore) is verified on hardware.

## 1. Hardware

Z-Pi 7 (Z-Wave 700, Z-Wave.me Razberry family) wired through a **CH340 USB-TTL adapter**,
`USB\VID_1A86&PID_7523`, at **115200 8N1**. Rated **3.3 V, 75 mA max**: power it from a supply
that can actually deliver that, *not* from the adapter's 3.3 V pin. See the power section below,
which is the one thing to get right before anything else.

Identity as shipped:

| | |
|---|---|
| library string | `Z-Wave 7.11` |
| library type | **7 = Controller Bridge** |
| protocol | 7.11.0, build `0x00AF` |
| app version | 7.11 |
| ids | manufacturer `0x0000`, product type `0x0004`, product id `0x0004` (stock Silabs serialapi app) |
| home ID | random, its own; own node ID 1 |
| controller caps | `0x28` = real primary, **no nodes included** |
| RF region | `0x00` = **EU 868.42 MHz**, the band the thermostats use |
| NVM size | 49152 bytes (48 KiB) |
| `SERIAL_API_SETUP` subcmds | `0x6E` = set TX status report, set/get powerlevel, get/set RF region |

It arrives factory-fresh on its own empty network, so out of the box it hears nothing from a
DEVIlink installation.

## 2. What this module can and cannot do

Decoded from the 32-byte function bitmask in the `SERIAL_API_GET_CAPABILITIES` response: 80
functions supported. These are the ones that change how the software must be written:

| function | | consequence |
|---|---|---|
| `0xA8` APPL_COMMAND_HANDLER_**BRIDGE** | yes | **received frames arrive here, not on `0x04`**, which is clear. This is the single most important detail: code written against the plain `APPLICATION_COMMAND_HANDLER` silently receives nothing |
| `0xF2` SET_PROMISCUOUS_MODE | **no** | this module **cannot sniff**. A separate sniffer is needed to see what actually went out on air |
| `0x2E` NVM_BACKUP_RESTORE | yes | the NVM can be read out and written back, 16-bit offsets |
| `0x3D` extended NVM | no | use the legacy 2-byte-offset variant |
| `0x2B`/`0x2D` NVM ext write | no | there is **no direct NVM write**; a full-image restore is the only way in |
| `0x42` SET_DEFAULT | yes | required as the first step of a restore |
| `0x08` SERIAL_API_SOFT_RESET | yes | does **not** activate a restored image on this module (section 5.1) |
| `0x13` SEND_DATA, `0xD4` SEND_DATA_BRIDGE | yes | transmit path available |
| `0x10` SET_RF_RECEIVE_MODE | yes | can park the radio to keep a cloned node 1 off the air |
| `0x18` SEND_DATA_ABORT | no | a transmission cannot be cancelled once queued |
| `0xDA` GET_ROUTING_TABLE_LINE | no | no routing-table dump |
| `SERIAL_API_SETUP` "set node id base type" (`0x80`) | no | **node ids are 8-bit**; there is no 16-bit mode to account for |

`0x04` clear while `0xA8` is set is exactly consistent with library type 7, and the two facts
confirm each other.

### The bitmask over-reports

`MEMORY_GET_BYTE` (`0x21`), `MEMORY_PUT_BYTE` (`0x22`), `MEMORY_GET_BUFFER` (`0x23`),
`MEMORY_PUT_BUFFER` (`0x24`) and `NVM_GET_ID` (`0x29`) are all **advertised as supported but
do not answer** on this firmware. Probed directly, every one returned nothing, at offsets
0x0000, 0x0004 and 0x0008, while `MEMORY_GET_ID` answered immediately on the same port in the
same session.

This matters because the 500-series trick of writing the home ID straight to EEPROM offset 0
with `MEMORY_PUT_BUFFER` looks available from the bitmask and is not. **A full NVM restore is
the only write path into this module.** Treat the bitmask as a hint, not a contract.

### Power: give the module its own 3.3 V supply

The Z-Pi 7 is specified at **3.3 V DC, 75 mA maximum**. A CH340 USB-TTL module's 3.3 V pin
cannot be assumed to supply that: on many of these boards it comes from the CH340's own
internal regulator, which is intended for the chip's logic and is good for only a few
milliamps. Even where an AMS1117 is fitted, the pin is rarely specified for a continuous
radio load with transmit spikes on top.

**Give the Z-Pi 7 its own 3.3 V supply rated well above 75 mA and share only TXD, RXD and
GND with the adapter.** Feeding it from the adapter's 5 V pin through a proper 3.3 V
regulator is sufficient, since USB provides 500 mA. Add roughly 100 µF of bulk capacitance
plus a 100 nF ceramic at the module's 3.3 V/GND pins to absorb transmit spikes.

**A shared ground is mandatory.** UART is single-ended: TXD and RXD are voltages referenced
to ground, so without a common 0 V reference the link cannot work at all, and the signal
return current will try to flow through the pins' protection diodes instead. Tie the supply
ground, the module ground and the adapter ground together at one point:

```
3.3 V PSU (+)  ->  Z-Pi 7 3.3V (header pin 1)
3.3 V PSU GND  ->  Z-Pi 7 GND  (pin 6)
3.3 V PSU GND  ->  CH340 GND          <-- the shared ground
CH340 TXD      ->  Z-Pi 7 pin 8   (module RX)
CH340 RXD      <-  Z-Pi 7 pin 10  (module TX)
CH340 3.3V     ->  not connected
```

A floating supply output is ideal; an earth-bonded negative terminal forms a loop through
mains earth with the PC, usually harmless at this current but avoidable with a USB-fed
regulator.

Check logic levels at the same time: these adapters usually switch VCC *and* signal levels
together with one jumper. If it is set to 5 V, TXD idles at 5 V into a 3.3 V GPIO input, which
needs a level shifter.

If the adapter itself stops enumerating (Windows: `ConfigManagerErrorCode 10`, "device cannot
start"), try a different USB port first. `pnputil /restart-device "<instance id>"` also clears
a stuck device but needs administrator rights.

## 3. The duplicate-node-1 hazard

**Read this before putting the module on an existing network's home ID** (section 5, route B).

Z-Wave MAC-layer ACKs are generated by the module's firmware, not by the host. A module
carrying the network's home ID as node 1 therefore begins ACKing every frame addressed to
node 1 the moment its radio is on, colliding with the real CC's ACKs and provoking
retransmissions on a live heating system. Nothing in the host software can prevent this.

- **Power the original CC down for all on-air work.** This is the practical mitigation, and it
  is also how you swap between the original CC and the replacement.
- `SET_RF_RECEIVE_MODE` (`0x10`) parks the radio between tests.
- Picking a different node id is **not** a workaround: the thermostats address the CC as node
  1, so a module on any other id never receives them at all.

Rewriting the home ID offline avoids putting the live network into inclusion and never alters
the original CC's stored state, but it does not make testing invisible on air. Those are two
different things, and only the first is solved by the NVM route.

## 4. Serial API framing

Host and module exchange:

```
SOF LEN TYPE CMD <data...> CKS
```

- `SOF` `0x01` starts a data frame; `0x06` ACK, `0x15` NAK, `0x18` CAN stand alone
- `LEN` counts the bytes after itself including `CKS`, i.e. `3 + len(data)`
- `TYPE` `0x00` request (host to module), `0x01` response (module to host)
- `CKS` is `0xFF` XOR'd with every byte from `LEN` to the last data byte

Every data frame must be ACK'd by the receiver or the sender retransmits. Sending a bare NAK
right after opening the port makes the module abandon any half-written frame and start clean.

Callbacks complicate request/response matching: `SEND_DATA` answers **twice**, first a
response saying the frame was queued and then a request-type callback carrying the actual
transmit result. Only the callback says whether the node answered.

## 5. Getting onto a DEVIlink network

There are three ways to get the module talking to the thermostats. Which one fits depends on
whether you want to keep the existing network.

### Route A: a new network on the Z-Pi 7's own home ID - the straightforward way

This is **how the Z-Pi 7 is meant to be used**: it is the primary controller of its own network,
with the home ID it generated itself, and every existing DEVIlink RS and FT is added to that
network. Remove each one from the original CC's network, then include it with the Z-Pi 7.

- **It saves a great deal of work.** The Z-Wave stack handles inclusion, node IDs, ACKs,
  retries, routing and route discovery. None of the transmission layer has to be built by
  hand, unlike with a raw transceiver.
- No NVM editing and no duplicate-node-1 hazard: the original CC is simply no longer part of
  the network.
- The host still has to speak DEVIlink on top: the `91 00 02` payloads, the MAC, and the
  DEVIlink key exchange that follows each inclusion (section 8.4 of the protocol
  specification). The key can be the existing one or a new one.
- The cost: every device has to be re-included, and going back to the original CC means
  re-including every device into its network again.

This route was not run in this project; it is the module's normal mode of operation.

### Route B: rewrite the home ID in the module's NVM offline - keep the existing network

The module takes the existing network's home ID and becomes node 1, the address the
thermostats already use for the CC. Nothing is re-included, and the original CC's stored state
is never touched.

- **This is the route to use when you don't want to build a new network and re-add every
  device**, but want to keep the existing one and **swap between the original CC and the
  replacement being built**: power one down, power the other up (section 3).
- It needs the network's real home ID and its network key (sections 2.1 and 8.4 of the
  protocol specification).
- It is the route detailed in sections 5.1 to 5.3. The home-ID rewrite works and is verified.

### Route C: learn mode from the original CC

The original CC includes the module into its network as an additional controller. This was
not pursued:

- it changes live network state, since the original CC's node table gains an entry;
- the module would get a node ID of its own, not 1, and the thermostats only talk to node 1
  (section 3).

### 5.1 `NVM_BACKUP_RESTORE` (`0x2E`)

Worst case if a restore fails is a **factory-default module, not a brick**, recoverable only
from a backup taken beforehand. That is why the backup is step one and not negotiable.

- request: `FUNC 0x2E, operation, length, offsetMSB, offsetLSB, buffer...`
- response: `FUNC 0x2E, returnValue, length, offsetMSB, offsetLSB, buffer...`
- operations: open `0x00`, read `0x01`, write `0x02`, close `0x03`. Read, write and close are
  valid only after an open.
- return values: ok `0x00`, error `0x01`, operation mismatch `0x02`, disturbed `0x03`,
  end-of-file `0xFF`
- **backup:** open, read until end-of-file, close. Nothing else may use the Serial API
  meanwhile; if the close reports *disturbed* the image is inconsistent and must be discarded.
- **restore:** `SET_DEFAULT`, open, write the whole image, close, then **power-cycle the
  module** (point 1 below).

The module reports back the length and offset it actually used, which is not always what was
asked for, so **follow its numbers rather than your own**.

Three things about this module's `0x2E` differ from the documented happy path:

**1. A restored image is committed by a hard power cycle, not by `SERIAL_API_SOFT_RESET`.**
The programming guide says to finish a restore with the soft reset, and on this module that
**silently discards the whole image**: every write returns ok, the close returns ok, and after
the soft reset the home ID is back to the pre-restore value with the NVM byte-identical to the
previous contents. Reading the NVM straight back *before* any reset proves the writes do land:
the read-back matched what was written exactly. Cycling the module's own 3.3 V supply commits
the same image first time. **Write, close, then power-cycle the module; do not soft reset.**

**2. Writes are capped far below reads.** Reads work fine at 192 bytes per operation. A
192-byte *write* gets no response at all, not even an ACK. 64 and 32 both answer with status
ok, so use 64 for writes and 192 for reads. The Serial API frame length limit is not what binds
here; the module's write buffer is simply smaller.

**3. Long write sessions stall, at a random offset each run.** A session dies partway through
with no answer, at a different place every time. The offset it died on writes fine in
isolation, so the data is not at fault, and slower pacing does not help. Closing and reopening
the session clears it and the write resumes from the same offset. A full 48 KiB image
typically needs one or two such resyncs. The cause is unknown, but the resulting image verifies
byte for byte on read-back.

Also worth knowing: `close` can answer `0xFF` (end of file) rather than `0x00` after a read
that already hit EOF. That is a clean finish, not a failure; the status that actually matters
is *disturbed* (`0x03`), which means a write interleaved with the reads.

`SET_DEFAULT` additionally **wipes the RF region to `0xFE` (undefined)**. Restoring a full
image brings it back to `0x00`, but if a restore is abandoned partway the region must be set
again with `SERIAL_API_SETUP` subcommand `0x40`, or the radio is on no band at all.

### 5.2 Editing the image

The home ID lives in NVM3 object `ControllerInfoFile`, file id `0x50004`. Do **not** patch
raw bytes: NVM3 objects are CRC-protected and a hand-patched image will be rejected or
ignored.

`@zwave-js/nvmedit` round-trips the image through JSON and handles NVM3 serialization and
CRCs. Verified against `packages/nvmedit/src/convert.ts`: `nvmToJSON` emits a `controller`
object carrying `homeId` and `nodeId`, and `jsonToNVM` maps both back through
`nvmJSONControllerToFileOptions`.

```
npx @zwave-js/nvmedit nvm2json --in <backup.bin> --out nvm.json --verbose
#   edit controller.homeId -> the network's home ID, leave controller.nodeId at 1
npx @zwave-js/nvmedit json2nvm --in nvm.json --out patched.bin --protocolVersion 7.11.0
```

`json2nvm` needs the `meta` section that `nvm2json` produced from **this** module's own dump,
so always start from a fresh local backup rather than someone else's image.

The round trip works: the factory image converts to JSON, the home ID can be edited, and it
rebuilds to a 49152-byte image that re-parses with the new home ID. About 1200 of the 49152
bytes differ, far more than the 4 bytes of the home ID, because NVM3 re-serializes objects,
relocates them between pages and recomputes CRCs. That is expected, not a warning sign.

### The protocol file format: use the firmware's own version

**Use `--protocolVersion 7.11.0`, the module's firmware version.** That image (protocol file
format 1) commits on the first power cycle, runs with the new home ID, and keeps the RF region
at `0x00` and the correct version strings.

> **Notes.** `jsonToNVM` ignores the JSON's `format` field and derives it from
> `--protocolVersion`: 7.0.0-7.10.0 give format 0, 7.11.0 gives 1, 7.12.0 gives 2, and the
> version strings written into the image follow the same flag. The factory image reports
> `format: 0` although nvmedit's own table maps firmware 7.11 to format 1. That discrepancy
> turned out **not to matter**: a format-0 image (`--protocolVersion 7.10.0`) and a format-1
> image both appeared to be rejected at first, but both failures were really the soft reset
> discarding the image (section 5.1, point 1). With a power cycle, format 1 committed at once.
> Format 0 was never retried with a power cycle, and it stamps the wrong version strings
> (`7.0.0` / `7.10.0`) into the image, so there is no reason to use it.

**Keep the device I/O minimal.** Using the full zwave-js driver for the transfer would be less
code, but once the module carries a DEVIlink network's home ID the driver would start
interviewing and probing the DEVIlink nodes on its own initiative. A minimal Serial API
implementation transmits only when told to.

### 5.3 Procedure

1. Back up the pristine NVM and keep it. Everything later depends on it, and restoring it
   reverses everything.
2. Prove `nvm2json` accepts this firmware **before** anything destructive. Some 7.x builds fail
   with "Unsupported protocol file format" (zwave-js issue #5276); this one is accepted. A
   failure here costs nothing, because nothing has been changed yet.
3. Edit `controller.homeId`, convert back with `--protocolVersion 7.11.0`.
4. Restore, then **power-cycle the module's 3.3 V supply**, not a soft reset (section 5.1,
   point 1). Confirm that `MEMORY_GET_ID` reports the new home ID and node 1.
5. **Power the original CC down** (section 3), then listen.
6. Only if sending fails with a no-route error, add node entries to the NVM JSON. A CC in
   direct range of its thermostats may not need them, so test the cheap thing first.
7. One active register read against a known-good node.

## 5b. Reflashing it as a raw radio (RAIL) - not pursued, kept for reference

This is what it would take to make the Z-Pi 7 behave like the CC1101: full control of the
link layer, so it can run as a passive sniffer or as a transmitter by configuration. A CC1101
reached the same goal without risking the module, so this route was not pursued. The
groundwork is recorded here in case it is useful.

The ZGM130 module on the Z-Pi 7 holds an **EFR32ZG14**, an ordinary Series-1 EFR32. Replacing
the Z-Wave firmware with a **RAIL**-based application gives full PHY control and makes the
module a raw DEVIlink radio that reuses its matched antenna.

**Hardware facts:** the Z-Pi 7 **exposes SWD on six labelled pads, `VCC CK DO SO RT GND`** =
VCC, SWCLK (PF0), SWDIO (PF1), SWO (PF2, optional), RESET, GND. Programming needs only
CK/DO/RT/GND; leave VCC unconnected while the board runs on its own supply. On Silicon Labs'
Mini Simplicity header the same signals are pins 7, 8 and 3. The Pi GPIO header carries the
UART (GPIO 14/15) and possibly a reset line, but not SWD.

An ESP32 can serve as the probe by running a CMSIS-DAP firmware such as free-dap, driven by
OpenOCD (its `efm32` flash driver covers EFR32) or pyOCD. A J-Link is the smoother path if one
is available.

### Why RAIL suits it

RAIL has **native Z-Wave PHY support**, so the PHY part (preamble, sync word, FSK parameters)
is already done:

- `RAIL_ZWAVE_Init()`, `RAIL_ZWAVE_ConfigRegion(&RAIL_ZWAVE_REGION_EU)`
- `RAIL_ZWAVE_Baud_t` covers 9.6k / 40k / 100k and Long Range
- `RAIL_ZWAVE_SetHomeId(homeId, hash)` and `RAIL_ZWAVE_SetNodeId()` give hardware home-id and
  node-id filtering, plus a promiscuous option, which is what makes sniffing possible

DEVIlink uses the standard Z-Wave checksum, so no CRC override is needed. 700-series support
ends at SDK 7.21.x / GSDK 4.4-4.5; check the RAIL version bundled with the SDK used.

### The debug-lock risk - settle this before committing

**The debug-lock status was never tested.** EFR32ZG14 is **Series 1**, so debug lock works the
old AAP way: locked by clearing the Debug Lock Word, and the *only* way to regain access is a
**mass erase that wipes flash, SRAM and lock bits**.

If the module is shipped debug-locked, then:

- the existing firmware **cannot be dumped**, and
- unlocking **destroys** it, including the Gecko bootloader and the Serial API application.

Recovery would then mean flashing a bootloader plus a Serial API image from the SDK (official
700-series images stop at 7.21.x), which is doable but a project of its own, and any
board-specific calibration stored in erasable pages would be gone.

**So the first action is read-only: attach SWD and try to read the Debug Lock Word and some
flash.** If it reads, dump the full image and keep it next to the NVM backup before writing
anything. If it is locked, that is a decision point, not a step: a ~EUR 3 CC1101 reaches the
same goal without risking the module, at the cost of doing the PHY configuration by hand.

A physical power cycle has also been reported as necessary after an unlock and erase before the
part accepts programming, and an FG14 erratum warns that device erase can partially fail at low
voltage scale.

## 6. Host software

The host side splits into two layers.

**The Serial API layer:** framing, ACK/NAK handling, matching responses and callbacks to
requests, and NVM transfer. For the NVM:

- take a fresh backup of the module before every restore, automatically;
- refuse to restore an image whose size does not match the module's actual NVM, checked
  against a live backup rather than a hardcoded constant or an assumed NVM3 offset;
- follow the length and offset the module reports, and resync stalled write sessions
  (section 5.1).

**The CC side:** listening, and register reads and writes as node 1. The module adds the Z-Wave
frame and its checksum; the host builds the `91 00 02` DEVIlink payload, including the MAC
(`macverify.py`).

- Use the same decoding code for frames received by the module as for frames from a sniffer,
  so both are interpreted identically.
- **Verify the MAC before decoding anything**, and let only verified frames into the
  request/response pairing, so a corrupt request cannot mis-pair a later legitimate response
  (section 4 of the protocol specification).
- Check the request builder against real captured requests, byte for byte.

## 7. Lessons that cost time

- **Stop reading as soon as the awaited frame arrives.** Waiting out a full timeout on every
  exchange is harmless at probe scale, but an NVM backup is ~1500 round trips; at a 5-second
  timeout each, that is over two hours. With an early exit and 192-byte chunks the full 48 KiB
  takes **2 minutes**.
- **Frame `LEN` is one byte**, so a chunk payload cannot exceed ~248 bytes. 192 is comfortable.
- **Probe the functions you intend to use.** Five memory functions are advertised in the
  capability bitmask and none of them answer (section 2).
- **The thermostats' `FLAG` byte is not always `0x00`.** Testing the request builder against
  real captures rather than against expectation caught this. `FLAG` identifies the requesting
  node (section 4 of the protocol specification); for anything acting as the CC the value is
  `0x00`.

## 8. Open risks

- Operating the thermostats through the Z-Pi 7 has not been demonstrated end to end (see the
  status at the top).
- `SET_DEFAULT` runs before the restore writes, leaving a window in which the module holds no
  usable identity. The step-1 backup is the only way back.
- Duplicate node 1 on a live network (section 3): mitigated by powering the CC down, not by the
  NVM route itself.
- Whether `SEND_DATA` to a node absent from the module's NVM succeeds is **untested**; step 6
  of section 5.3 settles it.
- **Why long NVM write sessions stall is unknown** (section 5.1, point 3). The resync works and
  the image verifies on read-back, so it is handled rather than solved.

---

Copyright (c) 2026 Andreas Öhman. Licensed under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/); see `LICENSE-docs`. Quotations from Danfoss and DEVI documents remain the property of their owners.
