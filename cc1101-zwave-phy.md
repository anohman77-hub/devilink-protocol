# CC1101 register configuration for the DEVIlink PHY

How to configure a TI CC1101 to receive and transmit DEVIlink frames. The values come from the
ITU-T G.9959 PHY and the CC1101 datasheet formulas, and were then corrected and **verified on
hardware**:

- A CC1101 with these settings receives the installation's traffic with very close to 100 % of frames
  passing the checksum when using an external 868 MHz antenna (about 98 % with a plain 86 mm
  wire).
- With the original CC unplugged, it transmits as node 1 and is accepted by the thermostats
  (see section 2.2 of `devilink-protocol-specification.md`).

Everything here assumes a **26 MHz crystal**. TI recommends one below 869 MHz for EN 300 220
compliance, and most 868 MHz modules use one, but **check yours**, because every frequency value
scales with it. The module must also be an **868 MHz** variant; many CC1101 modules sold are
433 MHz versions with different matching.

Working code for everything below is in `reference-implementation/components/radio`.

Results in short:

| what | value | note |
|---|---|---|
| carrier, rate, deviation | 868.42 MHz, 40 kbps, ±20.6 kHz | section 2 |
| transmit bit rate | **within about 250 ppm of 40 000 bps**: 5× oversampled or asynchronous mode | section 4; the plain setting (−740 ppm) loses ~10 % of long frames |
| RX filter | **135.4 kHz** (`MDMCFG4 = 0xAA`) | 101.6 kHz passes only ~70 % of frames |
| receiver gain | **AGC target 36 dB** (`AGCCTRL2 = 0x44`) | section 3; SmartRF's 33 dB (`0x43`) loses 10-30 % of frames at about −69 to −74 dBm |
| polarity | **inverted**: sync `0xAA 0x0F`, every byte XORed with `0xFF` | section 3 |
| checksum | standard Z-Wave `0xFF` XOR, computed in software, hardware CRC off | a frame one bit off can be mended safely with the MAC's help: section 3 |
| preamble | 10 bytes of `0x55`, generated in software | |
| output power | `0xC0` (about +10 dBm) | ~0 dBm was too weak with a small antenna |
| antenna | 86 mm wire (λ/4) or an 868 MHz antenna | **placement matters more than angle** |

**Why a CC1101.** A raw transceiver gives full control of the link layer: any home ID and node
ID without inclusion, ACKs and routing headers built by your own code, and every frame on air
with its RSSI and frequency offset, including frames that fail the checksum. A Z-Wave module's
stack owns all of these.

Because you control the link layer, the same CC1101 can also run as a **pure receive-only
sniffer**: it simply never ACKs anything. A Z-Wave module ACKs frames addressed to it
automatically. This makes A/B testing easy: leave the original CC running with the CC1101
listening for a day, then power the original CC off and switch the CC1101 to transmit mode with
a single configuration entry.

## 1. PHY parameters

| | R1 | **R2 - what DEVIlink uses** | R3 |
|---|---|---|---|
| bit rate | 9.6 kbps | **40 kbps** | 100 kbps |
| coding | Manchester | **NRZ** | NRZ |
| modulation | FSK | **2-FSK** | GFSK |
| carrier (EU) | 868.42 MHz | **868.42 MHz** | 869.85 MHz |
| tone separation | 40 kHz ±10% | **40 kHz ±10%** | - |
| deviation | ±20 kHz | **±20 kHz** | ±29 kHz |
| frame check | 8-bit XOR | **8-bit XOR** | CRC-16 |

Normal DEVIlink traffic is **R2**, the NRZ case, which avoids the Manchester question
entirely. Inclusion runs at 9.6 kbps (R1), which you need only if you want to sniff or perform
an inclusion.

Frame on air:

```
preamble (>=10 bytes of 0x55)  SOF (0xF0)  <MAC frame>
```

The MAC frame is a classic Z-Wave frame ending in the standard checksum (`0xFF` XOR every
preceding byte); `macverify.py build` produces one. The length byte inside the frame (offset 7)
gives the total frame length, so a receiver needs no end-of-frame marker.

These are the bytes **as G.9959 defines them**. The CC1101 sees each of them inverted (section 3).

## 2. Derived register values

Computed from the datasheet formulas with f_xosc = 26 MHz:

- carrier: `FREQ = round(f * 2^16 / f_xosc)`
- rate: `R = ((256 + DRATE_M) / 2^28) * 2^DRATE_E * f_xosc`
- deviation: `f_dev = (f_xosc / 2^17) * (8 + DEVIATION_M) * 2^DEVIATION_E`
- filter: `BW = f_xosc / (8 * (4 + CHANBW_M) * 2^CHANBW_E)`

| quantity | target | register | achieved | error |
|---|---|---|---|---|
| carrier | 868.420 MHz | `FREQ2=0x21 FREQ1=0x66 FREQ0=0x99` | 868.420074 MHz | **+0.09 ppm** |
| bit rate R2 | 40 000 bps | `DRATE_E=10 DRATE_M=147` | 39 970.4 bps | −0.074% |
| bit rate R1 | 9 600 bps | `DRATE_E=8 DRATE_M=131` | 9 595.9 bps | −0.043% |
| deviation | 20 000 Hz | `DEVIATION_E=3 DEVIATION_M=5` → `DEVIATN=0x35` | 20 629.9 Hz | +3.1% |
| RX filter (R2) | ≥80 kHz plus offsets | `CHANBW_E=2 CHANBW_M=2` | **135.4 kHz** | - |
| RX filter (R1) | ≥50 kHz | `CHANBW_E=3 CHANBW_M=3` | 58.0 kHz | - |

The carrier lands within a tenth of a ppm, comfortably inside G.9959's ±27 ppm.

**The R2 bit rate is the exception:** −0.074 % is −740 ppm, and the CC1101's granularity
allows nothing closer at this rate. That is fine for receiving, but too far off for
transmitting long frames. Section 4 gives two ways around it.

**On the deviation:** 20 629.9 Hz is the closest the CC1101's granularity allows, giving 41.26
kHz tone separation against a spec of 40 kHz ±10% (36-44 kHz), well inside. The alternative
(`DEVIATION_M=4`) gives 19 043 Hz, −4.8%, which is also in spec but further off. The resulting
modulation index is h = 1.03, essentially the ideal h = 1 for this rate.

**On the RX filter:** the 40 kbps ±20 kHz signal is about 80 kHz wide, but the nodes do not
transmit exactly on 868.42 MHz: offsets of 10 kHz and more were measured (section 2.2 of the
protocol specification). That pushes one edge of the signal out of a tight filter.

> **Tested:** the narrower 101.6 kHz filter (`CHANBW_E=3 CHANBW_M=0`, `MDMCFG4 = 0xCA`) passed
> about 70 % of frames, with isolated bit errors, worse on long frames. 135.4 kHz passed about
> 98 % under the same conditions (99 % of frames under 30 bytes, 92 % of longer ones). Freezing
> the AGC at sync (`AGCCTRL0 = 0x95`) and changing `FREQOFF` or `BSCFG` made no difference or
> made it worse.

Combined bytes:

- R2: `MDMCFG4 = 0xAA`, `MDMCFG3 = 0x93`
- R1: `MDMCFG4 = 0xF8`, `MDMCFG3 = 0x83`

## 3. Packet handling - the part that matters most

**Switch off everything the CC1101 would normally do for you.**

| field (`PKTCTRL0`) | value | why |
|---|---|---|
| `WHITE_DATA` | 0 | R1/R2 have no data whitening |
| `PKT_FORMAT` | 00 | normal FIFO mode |
| `CRC_EN` | **0** | the Z-Wave checksum is an 8-bit XOR, computed in software |
| `LENGTH_CONFIG` | TX: 00 (fixed), RX: 10 (infinite) | Z-Wave's length byte sits at offset 7 and counts the *whole* frame. The CC1101's variable-length mode wants the length as the first byte, so it cannot be used. |

So `PKTCTRL0 = 0x00` while transmitting and `0x02` while receiving.

### Polarity: the CC1101's tone mapping is the inverse of Z-Wave's

**Confirmed on hardware.** Every byte the CC1101 sends or receives is the bitwise inverse of the
byte on air as G.9959 defines it:

- the sync word is `0x55 0xF0` inverted: `SYNC1 = 0xAA`, `SYNC0 = 0x0F`;
- XOR every received byte with `0xFF`;
- XOR the whole transmit buffer with `0xFF`, preamble and SOF included.

The register values themselves are unchanged by this. CC11xx-based Z-Wave sniffers make the same
assumption.

### For transmitting: emit the preamble yourself

Set `MDMCFG2 = 0x00`, i.e. `SYNC_MODE = 000` (no preamble or sync generation), and put the
**entire** on-air byte sequence into the FIFO, then XOR it with `0xFF`:

```
55 55 ... 55   F0   <MAC frame including its checksum>
└ >=10 bytes ┘ SOF
```

Set `PKTLEN` to the exact number of bytes loaded. This gives exact control and avoids a
subtlety: the CC1101's automatic preamble is `0xAA` (`10101010`), while G.9959 specifies `0x55`
(`01010101`). They are the same alternating pattern a half-bit apart, but splicing an `0xAA`
preamble onto a `0x55…` sync word creates two adjacent zero bits and breaks the run.

**The FIFO is 64 bytes.** The largest DEVIlink frame observed is 53 bytes, so 53 + 1 SOF + 10
preamble = **exactly 64**: it just fits with a 10-byte preamble. For anything longer, load what
fits, strobe `STX` and top the FIFO up as it drains (a byte leaves every 200 µs at 40 kbps).
Transmitting 5× oversampled (section 4) multiplies the bytes by five, so topping up becomes
the normal case.

`MCSM1 = 0x30` returns the chip to IDLE when the last byte is out; switch back to receive
settings from there.

### For receiving: let the CC1101 find the sync

Set `MDMCFG2 = 0x02` (`SYNC_MODE = 010`, 16/16 bits) with `SYNC1 = 0xAA`, `SYNC0 = 0x0F`, so it
locks onto the final preamble byte plus the SOF. The FIFO then starts at the first home ID byte.

Use **infinite length** (`PKTCTRL0 = 0x02`) and take the frame length from offset 7:

1. When the first byte arrives, read `RSSI` and `FREQEST` (the frequency offset of this frame).
2. Wait until at least 9 bytes are in, then read them, including the length byte.
3. Either switch to fixed length with `PKTLEN` = the frame's length, so the chip stops at the end
   of the frame, or stay in infinite length, read until the computed end and flush the FIFO.
4. Reject a "frame" whose length is outside 10-64 bytes. A 16-bit sync word matches random noise
   every few seconds, and its length byte is then random.

Per the CC1101 errata, never read the last byte in the RX FIFO while the chip may still be
writing it.

**Keep the SPI bus quiet while a frame arrives.** After the first byte, do not touch the chip
again until the length byte can be read, and then not again until the frame's computed end.

> **Tested:** polling the FIFO about every 100 µs during a frame left 15-31 % of frames corrupt,
> mostly with one bit flipped and three times as often in the middle of a byte as at its edges:
> errors in step with the reads. Going quiet only after the length byte still left extra errors
> around bytes 4-11, where the polling and the switch to fixed length happened.

### For receiving: raise the AGC target one step (`AGCCTRL2 = 0x44`)

The three AGC registers decide how the receiver's gain follows the signal. The CC1101 amplifies
in three stages, two analog (LNA and LNA2) and one digital (DVGA), and the AGC adjusts them to
keep the signal's averaged amplitude after the channel filter near a target. Use SmartRF's usual
values with one change, the target:

| register | value | its fields |
|---|---|---|
| `AGCCTRL2` | **`0x44`**, not SmartRF's `0x43` | `MAX_DVGA_GAIN = 1`: the DVGA's highest gain step is not used. `MAX_LNA_GAIN = 0`: full analog gain. **`MAGN_TARGET = 4`: 36 dB** (`3` is 33 dB). |
| `AGCCTRL1` | `0x40` | `AGC_LNA_PRIORITY = 1`: the LNA's gain comes down before LNA2's. The carrier-sense thresholds, relative off and absolute at the target; nothing here uses carrier sense, but if you do, note that the absolute threshold moves with the target. |
| `AGCCTRL0` | `0x91` | `HYST_LEVEL = 2`: medium hysteresis. `WAIT_TIME = 1`: 16 samples after a gain change before measuring again. `AGC_FREEZE = 0`: the gain is never frozen. `FILTER_LENGTH = 1`: the amplitude is averaged over 16 samples. |

With `0x43`, frames heard at about **−69 to −74 dBm** failed the checksum far more often than
stronger *or weaker* ones: a band of errors in the middle of the range, well above the noise
floor. One step up, at 36 dB, most of the band is gone. The installation's frames failing the
checksum:

| level | target 33 dB (`0x43`) | target 36 dB (`0x44`) |
|---|---|---|
| −68 dBm and stronger | 0.07 % | 0 % |
| −69 / −70 dBm | 10 % | 0.9 % |
| −71 / −72 dBm | 31 % | 3.3 % |
| −73 / −74 dBm | 14 % | 1.8 % |
| −75 / −76 dBm | 4.6 % | 0.7 % |
| −77 to −84 dBm | 4.2 % | 0.3 % |

> **Tested:** for 12 hours the receiver drew one of the two targets at random each time it
> started receiving, and tagged each frame with the target it was received at, so both settings
> had the same hours, senders and conditions: about 7 300 frames each. Of the frames the nodes
> sent to the controller, 2.2 % failed at 33 dB and 0.4 % at 36 dB, and every node with any
> failures did better at 36 dB. The worst, a thermostat heard at about −74 dBm whose level rises
> about 3 dB into the band while its heating relay is on, went from 8.3 % to 2.6 %. The strongest
> nodes (−38 and −49 dBm) had no failures at either setting, so there is no sign of overload.
> Retries didn't change measurably: most of them are a thermostat missing the controller's
> frame, not the other way round.

- **The cause is not known.** If the band were where the AGC switches gain steps, a target
  3 dB higher should have moved it about 3 dB stronger. It didn't move: frames at −67 and
  −68 dBm stayed clean, and the band itself mostly disappeared. Freezing the gain at sync
  (`AGCCTRL0 = 0x95`) made no difference, and lowering LNA2 first (`AGCCTRL1 = 0x00`) made it
  worse. Higher targets (38-42 dB) were not tried.
- **Compare AGC settings within the same hours, and per sender.** Interleave them at random per
  reception, as above, because conditions change through a day: a heating relay alone moved one
  node by 3 dB. And compare each sender's frames, not only levels. Changing the target left the
  RSSI reading as it was (strong senders within 0.2 dB), but `AGCCTRL1 = 0x00` read the same
  senders 2-5 dB lower, which moves frames from one level to another.

### For receiving: mend frames that are one bit off

Many frames that fail the checksum are only one bit off, and the DEVIlink MAC makes it possible
to put that bit back with certainty. The Z-Wave checksum alone can't. It is a column parity, the
XOR of every byte, so after a single flipped bit the *syndrome* (the computed checksum XOR the
received one) has exactly one bit set. That shows which bit of a byte is wrong, but not which
byte. Flipping that bit back in each byte in turn gives one candidate frame per byte, and
something else has to pick the right one.

The rule:

1. **One bit only.** If the syndrome has more than one bit set, leave the frame alone.
2. **Try every byte.** A candidate *fits* if it parses as a frame (its length byte matches the
   bytes read), carries your home ID, and, if its payload is DEVIlink (`91 00 02 …`), passes the
   MAC.
3. **Mend only if exactly one candidate fits, and its flip is in a field that is then known
   exactly:**

   | the flipped bit is in | mend? | why |
   |---|---|---|
   | the DEVIlink body or the MAC itself | **yes** | only the right candidate passes the MAC; a wrong one passes 1 in 2³² |
   | the `91 00 02` header | **yes**, when the MAC then passes | the header is a constant the MAC check requires; put back, it is as sure as the body |
   | the home ID or the length byte | **yes**, in a frame the MAC proves, or an ACK | your home ID is known, and the length must match the bytes read; see below for why the MAC must prove the frame |
   | `src`, `p1`, `p2`, `dst`, the routing header, the checksum byte | **no** | the MAC does not cover them (protocol specification, section 8.2), so the same flip in any of these bytes gives a frame that fits: several candidates, no way to choose |

4. **Use a mended frame like a good one:** ACK it, and log it as repaired with its byte and
   bit. When comparing receiver settings, still count it as a checksum failure, so that the
   repair doesn't flatter a worse setting.

**Why the home ID needs a proven frame.** Several errors can pass for one. In one capture, five
wrong bits cleared a frame's routed flag and broke its `91 00 02`, leaving what looked like a
plain frame with one home ID bit off. Mended on the home ID alone, it would have become a wrong
frame that nothing else checks. Requiring the MAC refuses it. An ACK has no payload to prove,
but it is short and is used only if it is the ACK you are waiting for, from that node with that
sequence number.

**Why it is safe:**

- **A mend can only be wrong in the way a good-looking frame can be wrong.** Once the one bit is
  put back, any errors still left must cancel in the checksum and stay out of the MAC's reach,
  the home ID and the length byte. That means an even number of errors in the same bit position
  of the unprotected header bytes. A frame with exactly those errors passes its checksum as
  received, with no repair at all (protocol specification, "Verify the MAC first"). So a mended
  frame's body is as sure as the MAC, and its addresses are as sure as the checksum, like any
  other frame's.
- **Anything ambiguous stays bad.** A refused frame costs a retry, which the sender makes
  anyway; a wrong mend could put a wrong value into the controller. The rule refuses whenever
  it can't be sure.
- **Test it against captures.** Flip every bit of each captured frame in turn and run the
  repair. It must mend exactly the flips in the fields above, always back to the captured frame,
  and refuse the rest.

> **Tested:** about two thirds of the one-bit errors were in the home ID, the four bytes right
> after the sync word. With SmartRF's AGC target (33 dB), about half of the frames to the
> controller that failed the checksum were one bit off and mended this way. Early repairs were
> each checked against a sniffer's copy or the exchange around them, and all were right.
> Mending the `91 00 02` header, which was added later, put back about 37 more frames a day
> over three days, mostly at 33 dB. None was wrong: each matched a clean copy received
> afterwards or the repeater's relay, or carried the same payload and MAC as a later resend.
> About one in sixteen had no clean copy at all, so that message would otherwise have been lost.
> At the 36 dB target fewer frames fail, and the header adds only a few mends a day.

**Beyond one bit.** The errors bunch at the start of a frame, and only one home ID and one
expected ACK are on air at a time, so more can be inferred, with more care. Each of these is
taken only if the result proves itself: the checksum, known nodes as `src` and `dst`, and the
MAC wherever there is a payload.

- **The ACK you are waiting for.** You know all 10 bytes of it. A frame that starts when that
  ACK is due (a few milliseconds after your frame) and is within 3 bits of it is that ACK.
- **A frame read one bit late.** If the sync matched a bit late, the frame reads as garbage, and
  shifting it back by one bit makes it pass.
- **A home ID 1-3 bits off yours.** Put yours in.

At the 33 dB target these would have mended about 80 more frames in 18 hours, and none that
could be checked against a clean copy was wrong. At 36 dB they mend about three in ten hours.
They are worth it only where many frames fail.

### Calibration

`MCSM0 = 0x08` turns automatic calibration off. A calibration costs about 0.7 ms, which with
autocal would sit between a received frame and your ACK, and between your frame and listening
for its ACK. Instead, strobe `SCAL` while idle every few minutes, as TI suggests, and after a
temperature change. (`MCSM0 = 0x18`, calibrating on every IDLE → RX/TX, also works, at the cost
of that delay.)

## 4. Transmit bit rate: it has to be close to exact

After the polarity, this is the setting that decides how reliably the thermostats hear you. With
a 26 MHz crystal the nearest R2 setting, `DRATE_E=10 DRATE_M=147`, gives 39 970.4 bps,
**−740 ppm**; the next one up, `DRATE_M=148`, gives +1 740 ppm. −740 ppm passes every receive
test, and the thermostats answer it, but they miss about one long frame in ten.

### What the thermostats tolerate

What counts is how far the bit clock has drifted by the end of a frame: the rate error times
the number of bits. A repeater gives the cleanest measure: a thermostat that relays your frame
has decoded it, and you hear the relay. Over full nights on a live installation, with a few
thousand frames per setting:

| transmit rate | error | drift at the end of a 27-byte / 57-byte frame | short frames relayed | long frames relayed |
|---|---|---|---|---|
| `DRATE_M=147` | −740 ppm | 0.16 / 0.34 bit | 99 % | 87 % |
| 5× oversampled | −244 ppm | 0.05 / 0.11 bit | 99 % | 98.7-99.4 % |
| asynchronous, timer-driven | ~0 (the crystals' error) | ~0 | 99.7 % | 99.7 % |

For frames sent directly, the first frame of each exchange (a long one) was answered first time
93.9 % of the time at `DRATE_M=147`, against 97.8-98.2 % at 5× and 98.2 % asynchronous. The
original controller's frames were missed about 1-2 % of the time.

> **Tested:** at `DRATE_M=148` delivery broke down. In a 15-minute test fewer than half the
> requests got through even with retries, and repeaters relayed 4 of 88 frames. Its short frames
> (0.38 bit of drift) fared about like `DRATE_M=147`'s long ones (0.34 bit): what counts is the
> drift, not the frame length.

**Rule of thumb:** keep the drift at the end of the longest frame under about 0.15 bit,
counting from the SOF, where the receiver locks on. A 64-byte frame is 512 bits after it, which
means within about 250 ppm.

**Receiving needs no change.** The CC1101's receiver tracks the senders' offsets: at
`DRATE_M=147`, strong frames (−70 dBm and better) failed the checksum only 0.1-0.2 % of the
time. The failures at middling levels come from the receiver's gain, not from the rate (section
3). Switch the transmit rate in for each frame, and back to the receive setting afterwards.

**ACKs can stay at the plain rate.** A 10-byte ACK is 80 bits after the SOF: 0.06 bit at
−740 ppm, well inside the margin. In plain FIFO mode the whole ACK fits the FIFO, is loaded
before `STX` and ends by itself (`MCSM1`), so nothing can disturb it inside the 1 ms turnaround.

### Option 1: 5× oversampling (FIFO mode)

Send every bit as five identical chips, at five times the rate. The thermostats see ordinary
40 kbps NRZ, with the same tones and edges exactly five chips apart, and the 200 kBaud setting
lands much closer to the ideal. The nearest setting for N chips per bit, with
f_xosc = 26 MHz (recompute for other crystals):

| N | `DRATE_E` | `DRATE_M` | chip rate | bit rate | error |
|---|---|---|---|---|---|
| 1 | 10 | 147 | 39 970.4 | 39 970.4 | −740 ppm |
| 3 | 12 | 46 | 119 812.0 | 39 937.3 | −1 567 ppm |
| 4 | 12 | 147 | 159 881.6 | 39 970.4 | −740 ppm |
| **5** | **12** | **248** | **199 951.2** | **39 990.2** | **−244 ppm** |
| 7 | 13 | 97 | 280 090.3 | 40 012.9 | +323 ppm |
| 9 | 13 | 198 | 360 229.5 | 40 025.5 | +637 ppm |

For 5×, write `MDMCFG4 = 0xAC` (the RX filter bits unchanged, `DRATE_E=12`) and
`MDMCFG3 = 0xF8` (`DRATE_M=248`). The deviation register stays as it is.

Expand each bit of the on-air buffer (preamble, SOF and frame, after the `0xFF` XOR) into five,
MSB first. The bytes multiply by five, and the largest frame (75 bytes on air) becomes 375:

- **Over 255 bytes:** set `PKTLEN` to the total length mod 256 and start in infinite length
  (`PKTCTRL0 = 0x02`). Once fewer than 256 bytes remain to be sent, switch to fixed length
  (`0x00`), and the chip stops at the end, as the datasheet describes.
- **The FIFO now drains a byte every 40 µs,** so 64 bytes last 2.56 ms. Load 64, strobe `STX`,
  then poll `TXBYTES` and top up until the frame is in.
- **Underflow:** if the top-up stalls for more than about 2 ms (a flash write, a long interrupt,
  a higher-priority task, heavy external-RAM traffic), bit 7 of `TXBYTES` sets and the frame is
  cut short. Check for it, and for a frame on air for less time than it should take. Treat
  either as a lost copy for the MAC to retry, not as an error.
  > **Tested:** a handful of copies a night underflowed, all during CPU-heavy work and all
  > recovered by the retry.

### Option 2: asynchronous serial mode, bits from a timer

In asynchronous serial mode the CC1101 has no FIFO in TX. It modulates whatever level it sees
on GDO0 ("In TX, the GDO0 pin is used for data input", datasheet §27.1), sampling it at 8× the
programmed data rate. The bit timing then comes from the microcontroller, which can drive GDO0
at exactly 40 000 bps from its own crystal:

- **Use a peripheral with DMA** so the CPU cannot disturb the timing, for example the ESP32's
  RMT, a timer with DMA, or an RP2040 PIO.
- **Encode the whole frame into the peripheral's buffer before starting.** Then nothing
  depends on the CPU once the bits run.

During an async frame use `PKTCTRL0 = 0x32` (asynchronous serial), `MDMCFG2 = 0x00`, and the 5×
rate registers. The rate no longer sets the bit rate; it sets the sampling, at 8 × 200 kBaud =
1.6 MHz, so edges land within 0.6 µs (1/40 bit) instead of 1/8 bit at the plain rate.

1. Build the bytes as in FIFO mode: preamble, SOF and frame, all XORed with `0xFF`.
2. `SIDLE`; write the 5× rate, `MDMCFG2 = 0x00` and `PKTCTRL0 = 0x32`; strobe `STX`.
3. Start the bit stream with a lead-in at a constant level, so the whole preamble goes on air.
   150 µs is twice the datasheet's ~75 µs from IDLE to TX without calibration.
4. After the last bit, hold its level (no extra edge) and wait for the peripheral to finish.
   Then `SIDLE` to stop the carrier, and restore the receive settings (`MDMCFG2 = 0x02`,
   `PKTCTRL0 = 0x02`, the receive rate).

On air this performs like 5×: once the drift is about 0.1 bit, it no longer limits delivery.
But with no FIFO there are no underflows: a CPU stall can delay a frame, but can't break it.

**Wiring GDO0 when there is no pin to spare.** GDO0 can share the SI (MOSI) line. Connect
GDO0 to SI through 10 kΩ, and hand the microcontroller's MOSI pin to the timer peripheral for
the duration of each async frame only. On an ESP32 that is a change in the GPIO matrix, with no
rewiring. It works because:

- With CSn high, the chip ignores SI and SCLK, so the bit stream on the line means nothing to
  the SPI side.
- At all other times GDO0 is 3-state (`IOCFG0 = 0x2E`), so through 10 kΩ it neither drives nor
  loads the line. In FIFO mode its input is ignored.
- Even when GDO0 drives (after reset it is a clock output), the microcontroller's own drive wins
  easily against 10 kΩ.

Check the link at boot, with CSn high and the microcontroller's pin as an input:

1. Set GDO0 to a constant 1 (`IOCFG0 = 0x6F`) with the pin's pull-down on.
2. Set it to a constant 0 (`IOCFG0 = 0x2F`) with the pull-up on.

Reading 1 then 0 means the link is there. Reading the pulls means there's no resistor; anything
else points at a bad joint or a short. Afterwards, read the chip's `VERSION` register to confirm the SPI still works.
If anything is off, fall back to 5×.

## 5. Full register list

The first group determines whether you are on the air correctly. The FOC and BSCFG values are
SmartRF-typical and worked as they are; the AGC target is one step above SmartRF's (section 3).

```c
/* CC1101 @ 26 MHz XOSC - DEVIlink / Z-Wave R2: 868.42 MHz, 40 kbps, 2-FSK, +-20 kHz.
   Hardware CRC off: the Z-Wave checksum (0xFF XOR) is computed in software.
   Polarity is inverted: XOR every byte sent or received with 0xFF. */
static const uint8_t cc1101_devilink_r2[][2] = {
    /* --- these determine whether you are on the air correctly --- */
    {0x0D, 0x21},  /* FREQ2    868.42 MHz                             */
    {0x0E, 0x66},  /* FREQ1                                           */
    {0x0F, 0x99},  /* FREQ0    +0.09 ppm error                        */
    {0x10, 0xAA},  /* MDMCFG4  CHANBW 135.4 kHz, DRATE_E=10           */
    {0x11, 0x93},  /* MDMCFG3  DRATE_M=147 -> 39970 bps (RX; for TX
                                see section 4)                        */
    {0x12, 0x02},  /* MDMCFG2  2-FSK, no Manchester, 16/16 sync (RX);
                                TX sets 0x00 (no preamble/sync)       */
    {0x15, 0x35},  /* DEVIATN  +-20.6 kHz                             */
    {0x08, 0x02},  /* PKTCTRL0 no whitening, no CRC, infinite (RX);
                                TX sets 0x00 (fixed length)           */
    {0x07, 0x00},  /* PKTCTRL1 no address check, no status append     */
    {0x06, 0xFF},  /* PKTLEN   set per frame                          */

    /* --- sync word: last preamble byte + SOF, inverted --- */
    {0x04, 0xAA},  /* SYNC1    0x55 ^ 0xFF                            */
    {0x05, 0x0F},  /* SYNC0    0xF0 ^ 0xFF                            */

    /* --- front end / housekeeping --- */
    {0x02, 0x06},  /* IOCFG0   GDO0: sync seen .. end of packet;
                                0x2E (3-state) if GDO0 is wired as the
                                async data input (section 4)          */
    {0x0B, 0x06},  /* FSCTRL1  IF 152 kHz                             */
    {0x0C, 0x00},  /* FSCTRL0  no frequency offset                    */
    {0x13, 0x22},  /* MDMCFG1  CHANSPC_E=2 (NUM_PREAMBLE unused)      */
    {0x14, 0xF8},  /* MDMCFG0  channel spacing, unused at CHAN=0      */
    {0x0A, 0x00},  /* CHANNR   channel 0                              */
    {0x18, 0x08},  /* MCSM0    manual calibration, PO_TIMEOUT 64      */
    {0x17, 0x30},  /* MCSM1    IDLE after RX and after TX             */
    {0x03, 0x47},  /* FIFOTHR                                         */
    {0x22, 0x10},  /* FREND0   PA index 0                             */
    {0x21, 0x56},  /* FREND1                                          */
    {0x23, 0xE9},  /* FSCAL3                                          */
    {0x24, 0x2A},  /* FSCAL2                                          */
    {0x25, 0x00},  /* FSCAL1                                          */
    {0x26, 0x1F},  /* FSCAL0                                          */
    {0x2C, 0x81},  /* TEST2                                           */
    {0x2D, 0x35},  /* TEST1                                           */
    {0x2E, 0x09},  /* TEST0    VCO core, 868 MHz                      */

    /* --- receive-side tuning (SmartRF-typical but for AGCCTRL2) --- */
    {0x19, 0x16},  /* FOCCFG                                          */
    {0x1A, 0x6C},  /* BSCFG                                           */
    {0x1B, 0x44},  /* AGCCTRL2 AGC target 36 dB (SmartRF: 0x43,
                                33 dB, loses frames; see section 3)   */
    {0x1C, 0x40},  /* AGCCTRL1                                        */
    {0x1D, 0x91},  /* AGCCTRL0                                        */
};

/* PA table, 868 MHz. 0xC0 ~ +10 dBm, the CC1101's maximum; 0x60 ~ 0 dBm.
   Always write the PA table as a burst. */
static const uint8_t cc1101_patable[8] = {0xC0, 0, 0, 0, 0, 0, 0, 0};
```

> **Tested:** at `0x60` (about 0 dBm) with a stubby spring antenna on the module, a sniffer 2 m
> away heard nothing; at `0xC0` it did.

## 6. What was checked, in the order it would bite

These are the things that stop a first transmission from getting a response.

1. **Bit order within a byte: no change needed.** The CC1101 transmits MSB-first and so does
   G.9959.
2. **Preamble length: 10 bytes works.** That is the G.9959 minimum at R2 (Table A.10).
   > **Tested:** a 20-byte preamble on data frames (ACKs kept at 10) brought no clear gain, and
   > it stops a long routed frame from fitting the FIFO in one load.
3. **End of frame: none needed.** The in-frame length byte is enough; nothing is appended.
4. **FSK polarity: inverted.** See section 3. This was the one setting that had to change from
   the datasheet-derived configuration.
5. **Manchester for R1: not verified.** This matters only for inclusion traffic at 9.6 kbps. The
   CC1101's Manchester implementation may not match G.9959's bit mapping; if it doesn't, encode
   in software and leave `MANCHESTER_EN = 0`.
6. **Transmit bit rate: closer than the plain setting allows.** At −740 ppm the thermostats
   answer, so it doesn't stop a first transmission, but they miss about one long frame in ten.
   See section 4.

Two further transmit settings were tried and dropped:

> **Tested:** moving the transmit carrier about 8 kHz down, onto the offset at which the FTs
> are heard, made things worse: more of the frames sent to the FTs went unanswered, and the FTs
> it centred on did worst. Keep the nominal 868.42 MHz.
>
> At the plain bit rate (`DRATE_M=147`), the unanswered frames seemed to follow distance: near
> FTs (about −55 dBm) answered about 99 % of frames first time, distant ones (about −76 dBm)
> about 90 %. Most of that turned out to be the bit-rate error (section 4), to which weak links
> are the most sensitive. With the rate fixed, nearly every node answers about 98-100 % first
> time, and only the most distant ones still miss noticeably more.

### Antenna and placement

**Where the antenna is matters more than which way it points.** Three 20-30-minute passive
logs, all with the CC running and the same 86 mm wire antenna, compared two positions:

| receiver position | all frames failing the checksum | the CC | FT A (2 m from location 1) | FT B | FT C (distant) |
|---|---|---|---|---|---|
| location 1, horizontal | 17 % | −80 dBm, 31/298 bad | −67 dBm, 6/81 bad | −67 dBm | −81 dBm |
| location 1, **vertical** | 18 % | −76 dBm, 22/215 bad | −63 dBm, 0/67 bad | −79 dBm | −87 dBm |
| location 2, vertical | **10 %** | −66 dBm, **0/280 bad** | −60 dBm, 0/71 bad | −74 dBm | −79 dBm |

- **The angle alone made little difference.** At location 1, turning the antenna vertical
  gained 4 dB on FT A and removed its errors, but cost 12 dB on FT B and 6 dB on FT C, and left
  the overall error rate where it was. That fits indoor reflections more than a clean
  polarisation mismatch.
- **The better position won.** At location 2 the CC's own frames went from about 10 % bad to
  none.
- **Keep hands away from the antenna.** In one test, a person working a few centimetres from
  the antenna for every step coincided with much worse reception of FT A (23 of 56 frames bad
  at −72 dBm, against 6 of 81 at −67 dBm in the same spot earlier), enough to lose routed
  replies. That the person caused it is inferred, not measured.

> **Compared with the Suphacap:** side by side (25 cm apart) for 20 minutes, the CC1101
> decoded 574 frames and the Suphacap 297. Neither was a superset: the Suphacap decoded 28
> frames the CC1101 missed, and the CC1101 305 the Suphacap missed. That spot was poor for the
> Suphacap, which decoded nothing at all from four of the nodes.

**For a controller:** choose the spot by measuring (a 20-minute passive log, bad checksums
counted per node), put the antenna on a lead rather than behind a panel people touch, and keep
hands away from it.

## 7. How to verify, in order

1. **Receive.** Configure for receive and confirm that you decode the traffic a sniffer sees,
   with the checksum passing. Log `RSSI` and `FREQEST` per frame: an RSSI peak with no sync
   points at the polarity or the sync word; synced frames with bad checksums point at the RX
   filter or the antenna position.
2. **Transmit a harmless frame.** Send a NOP between two node numbers the installation doesn't
   use, with no ACK request, so every device ignores it. For the example network in the
   protocol specification (home ID `C0FFEE01`), node 231 → node 232:

   ```
   c0 ff ee 01 e7 01 00 0b e8 00 2a
   ```

   A sniffer that marks this frame good proves the PHY, the polarity, the framing and the
   checksum all at once. Check it in a log against the home ID the sniffer reports: the
   original Suphacap misreports home IDs (section 2.1 of the protocol specification), so its
   logged checksum will not look standard unless you substitute the real home ID.
3. **Talk to a node.** With the original CC unplugged, send a register read as node 1, for
   example the CC's routine status read of FT 2:

   ```
   macverify.py build --home-id C0FFEE01 --src 1 --dst 2 10 0a 10 0c 00 20 03 f0 70 19
   c0 ff ee 01 01 41 01 1b 02 91 00 02 10 0a 10 0c 00 20 03 f0 70 19 6e 42 d5 64 c5
   ```

   (with the example network key in `DEVILINK_KEY`). A MAC ACK and a reply with a valid MAC
   confirm the thermostats accept you; ACK the reply within the MAC-layer timing (section 2.3
   of the protocol specification).

Step 2 is self-contained: it needs no cooperation from the heating system, and it settles the
PHY before anything else is tried.

---

Copyright (c) 2026 Andreas Öhman. Licensed under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/); see `LICENSE-docs`. Quotations from Danfoss and DEVI documents remain the property of their owners.
