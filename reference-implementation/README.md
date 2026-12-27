# Reference implementation: a DEVIlink sniffer and controller

Example code for the documents one folder up: an ESP32 with a TI CC1101 radio that first
**listens** to an existing DEVIlink / Danfoss Link network until it knows all it needs, and can
then **take over as its controller** (CC). One firmware does both.

- **As a sniffer** it finds the home ID, the 128-bit network key, which node is a floor thermostat
  (FT) and which a room sensor (RS), which FT and RS share a room, and the rooms' settings when
  they are sent. It never transmits.
- **As the controller** it answers the RS units, runs every FT's heat demand, and handles routing
  through repeaters and RS units that have lost the CC.

It is meant to be read and built upon. It gives a head start to anyone who wants to build a more
advanced controller for their DEVI / Danfoss floor heating: it covers the "boring" parts, so you
don't have to reinvent the wheel on the basics. It is small rather than complete: see
[What is left out](#what-is-left-out).

## Status

| what | tested |
|---|---|
| Frames, MAC, register messages, single-bit repair | on a PC, against vectors from [macverify.py](../macverify.py), a separate implementation |
| The sniffer's logic | on a PC, against a simulated four-room network with lost, damaged and repeated frames, a second Z-Wave network and noise |
| Control rules, route search, the lost-RS answers, transmit encodings | on a PC |
| The whole firmware | builds without warnings with ESP-IDF v6.1 for ESP32, ESP32-S3 and ESP32-C3 |
| **This cut-down version on real hardware** | **not yet** |
| **The full controller it is based on** | **on real hardware**: it has been heating my house for about 8 weeks |

**This cut-down reference implementation has not been run on real hardware, but the code it is based
on has.** It comes from my full controller, which also plans the heating by the Nord Pool day-ahead
electricity prices. That controller runs on an ESP32-S3 with a CC1101 in place of the original CC,
and at the time of writing it has been heating my house for about 8 weeks.

The sniffer is new and has never run on real hardware, in any version: I did my own listening with a
Suphacap Z-Wave sniffer, before I had even bought the CC1101.

So treat the first run as a test.

## Safety

- **Never let two controllers transmit in the same network.** Both would answer as node 1 and
  destroy each other's frames. Unplug the original CC before you use controller mode.
- **No controller, no heat.** The FTs stop heating when the CC goes silent. If this board crashes
  or loses power, the house gets cold; plugging the original CC back in restores it (switch this
  board off first).
- You are responsible for your heating system. Keep the original CC, and watch the first days.

What the code does about the first point:

- Transmit is off until controller mode turns it on; the sniffer never does.
- `mode cc` is refused until the board has listened for 5 minutes without hearing the original CC.
- After every start in controller mode it listens for 30 s before it sends anything.
- If it hears another CC, then or later, it stops transmitting until it is restarted.
- With `DEVILINK_TX_ALLOWED` off in menuconfig, the image contains no transmit code at all. Use
  that if you only want to listen.

## Hardware

- Any ESP32 board. The examples use an ESP32, ESP32-S3 or ESP32-C3.
- A CC1101 module for **868 MHz** (many are for 433 MHz) with a 26 MHz crystal, and an 868 MHz
  antenna or an 86 mm wire. See [cc1101-zwave-phy.md](../cc1101-zwave-phy.md), section 6, about
  placement.

| CC1101 | ESP32 | ESP32-S3 | ESP32-C3 |
|---|---|---|---|
| SCLK | 18 | 12 | 6 |
| SI (MOSI) | 23 | 11 | 7 |
| SO (MISO) | 19 | 13 | 2 |
| CSn | 5 | 10 | 10 |
| GDO0 | 23 (the MOSI pin), through **10 kΩ** | 11 (the MOSI pin), through **10 kΩ** | not connected |
| GDO2 | not connected | not connected | not connected |
| VCC | 3.3 V | 3.3 V | 3.3 V |
| GND | GND | GND | GND |

These are only defaults; set your own in menuconfig. **The CC1101 takes 3.3 V, not 5 V.**

### Transmit method: asynchronous is recommended

The firmware can send its data frames in two ways (cc1101-zwave-phy.md, section 4):

| | asynchronous (**recommended**) | 5x oversampled |
|---|---|---|
| bit rate | exactly 40,000 bps, timed by the ESP32's RMT | 244 ppm slow |
| if the CPU is busy | the frame can be late, but not broken | the CC1101's FIFO can run empty, which cuts the frame short; it is then sent again |
| GDO0 | needed | not needed |
| chips | ESP32, and those whose RMT has DMA, such as the ESP32-S3 | all, also the ESP32-C3 |

My full controller uses asynchronous transmit, with GDO0 tied to its MOSI pin in the same way.

1. **Wire GDO0.** Put a 10 kΩ resistor between the module's GDO0 and SI pins. SI keeps its direct
   wire to the MOSI pin, so no extra GPIO is needed. If you have one to spare, you can instead wire
   GDO0 straight to it and enter its number as *GDO0 GPIO* in menuconfig.
2. **Check it** once the board runs as controller: `status` shows transmit as `on (asynchronous)`.

Asynchronous transmit is on by default on the chips that can do it. The wiring is tested when
transmit is turned on. If GDO0 isn't connected, the log says so, 5x oversampling is used instead, and
`status` shows `on (5x)`. To always use 5x, turn off *DEVIlink reference > Send data frames in
asynchronous mode* in menuconfig.

A board that only listens doesn't need GDO0.

### 3-wire SPI

For boards short of pins, also in menuconfig: SO goes to the MOSI pin through about 1 kΩ, and no
MISO pin is used. It can be combined with asynchronous transmit.

## Build

Install [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) v6.1, then in this folder:

```
idf.py set-target esp32s3
idf.py menuconfig            # DEVIlink reference: pins and options
idf.py flash monitor
```

On the ESP32-S3 and C3 the console is on the chip's own USB port. If your board has a USB-to-serial
chip instead, choose UART under *Component config, ESP System Settings, Channel for console output*.

## Step 1: listen

Put the board where it hears both the CC and the thermostats, and type `sniff` now and then. It
shows what is known and what to do for the rest:

```
devilink> sniff
1. home ID       C0FFEE01
2. network key   not known. The CC sends it only when a device is added: on the
                 original CC, remove one device and add it again, with this
                 board near the CC
3. devices       4 FT, 4 RS (`nodes`). FTs show within minutes, an RS when it
                 calls, which can take 40 minutes; pressing its button helps
4. rooms         3 (`rooms`)
                 RS 9: room not known, most like FT 8 (3 of 3 floor temperatures agree)
...
```

1. **The home ID** takes a few minutes. If a neighbour has a DEVIlink system too, the board says so
   and you choose with `home`.
2. **The network key** is sent only when a device is included, in clear, to that device. Remove one
   device on the original CC and add it again while the board listens. Restarting the CC is not
   enough. Adding the node itself runs at 9.6 kbps, which this sniffer doesn't hear, but the key
   follows at 40 kbps, where it listens. A key is reported only after it has verified the MAC of at
   least two other frames; if the frame arrived with one wrong bit, that is worked out the same way.
   If you know the key already, enter it with `key`.
3. **The devices** sort themselves: the CC sends heat demand to an FT, and an RS calls the CC. A
   device that was removed and added again has a new node number; an RS is recognized as the same
   one by its `FLAG`.
4. **The rooms** are found in two ways, and either is enough:
   - *By itself:* the CC tells each RS its room's floor temperature, so the FT that reported the
     same value, time after time, is in that room. In simulation this took 2-4 hours in half of the
     runs, and longer with poor reception.
   - *By button:* change the setpoint at an RS by 3 °C or more, wait 10 s, change it back. The CC
     tells that room's FT at once.
5. **The settings** (on or off, setpoint, limits) are sent after a button press at the RS. They
   are taken only from frames whose MAC holds, so they need the key.

What is confirmed is kept in flash. You can also enter it yourself: `room add Kitchen 2 3` puts
FT 2 and RS 3 in one room, and `set 1 setpoint 21.5` sets its temperature. Entries made by hand are
never overwritten.

**The CC's floor minimums and schedules are never sent**, so they can't be found by listening. Note
your floor minimums from the CC's menus and enter them: `set 1 floor 20`.

## Step 2: take over

1. Check `rooms`. An FT that is in no room gets no heat.
2. Unplug the original CC and wait 5 minutes.
3. Type `mode cc`. It lists what is missing, or shows the rooms and asks you to confirm.
4. The board restarts, listens for 30 s, sets every FT to 0 and then to its real demand. The first
   demands can be 0 until each RS has called, which can take 40 minutes; pressing a button at the
   RS speeds it up.
5. Follow it with `rooms` and `status`.

To go back: `mode sniff`, or unplug the board, then plug the original CC in.

### The control values may not fit your house

Each room's demand (0-255) comes from a PI loop with two settings:

| setting | default | meaning |
|---|---|---|
| proportional gain | 130 | demand steps per °C below the setpoint |
| integral time | 960 minutes (16 hours) | how slowly the steady demand a room needs is built up |

**I found these two values in my own research, in one house.** With them, a PI loop like this one
mirrors what the original CC does there very closely: within about 2.5 demand steps on average, over
11 hours of its demand writes. They are not from DEVI.

The original CC is said to learn the house: according to its user guide, it learns how quickly each
room heats up, over the first one to two weeks. Whether that also changes these two values is not
known. This code doesn't learn anything, so 130 and 960 may not be exactly right for another house.
Change them in menuconfig, under *DEVIlink reference > Controller*.

## Console

| command | |
|---|---|
| `status` | mode, radio, counters |
| `sniff` | what is known, and what to do next |
| `nodes` | every device heard: kind, id, partner, temperature, signal |
| `rooms` | the rooms and their settings; as controller also temperatures and demand |
| `home [id]`, `key [key]` | show or enter the home ID or the network key |
| `room add <name> <FT> <RS>`, `room del <no>` | rooms by hand; RS 0 = none, for a floor minimum only |
| `set <no> on\|off\|name\|setpoint\|min\|max\|floor [value]` | a room's settings |
| `mode sniff\|cc` | listen only, or be the controller |
| `routes [forget]` | the learned routes, as controller |
| `raw on\|off` | print every frame, decoded |
| `erase yes` | forget everything |

**`key` shows your network key, and it is stored in flash unencrypted.** Whoever has it can control
the heating. Don't post it, or a log of the inclusion.

## The code

| folder | what | plain C |
|---|---|---|
| `components/cc1101` | the chip: registers, FIFOs, strobes | |
| `components/radio` | the Z-Wave PHY on it: receive, transmit in two ways, and the one gate all transmissions pass | the bit encodings |
| `components/zwave` | frames; the MAC (ACKs, clear channel, retries); routes, learned and searched for | frames, routes |
| `components/zwnet` | answers an RS that has lost the CC | the messages |
| `components/devilink` | the register messages, their MAC, and pairing answers with requests | all |
| `components/sniffer` | works out the network from what is heard | all |
| `components/controller` | the CC: `ctl_rules.c` for what is sent, `controller.c` for when | `ctl_rules.c` |
| `components/store` | what is kept in flash | |
| `main` | startup, the listening task, the console | |
| `test` | the PC test | all |

"Plain C" parts make no ESP-IDF calls of their own, so they can be used on other platforms and are
covered by the PC test. The comments refer to sections of the documents one folder up.

To run the test you need a C compiler, no hardware and no ESP-IDF:

```
sh test/run.sh              # CC="clang" sh test/run.sh for another compiler
```

`test/vectors.h` is made by `test/gen_vectors.py` from `macverify.py`, on the documents' made-up
example network.

## What is left out

Compared with the original CC:

- **Adding and removing devices.** This controller can only take over an existing network. Keep the
  original CC for adding devices, and run the sniffer again afterwards.

  It can be built as a separate component. Adding the node follows the Z-Wave standard and runs at
  9.6 kbps ([cc1101-zwave-phy.md](../cc1101-zwave-phy.md), sections 1 and 2, has the CC1101
  settings). The radio then goes back to 40 kbps to send the node the network key
  ([protocol specification](../devilink-protocol-specification.md), section 8.4). Two things are
  still open: the Manchester coding used at 9.6 kbps has not been verified on the CC1101, and the
  messages that follow the key are not decoded.
- Schedules, and the away, comfort and frost holds.
- Locking an RS's buttons, alarms, and anything with a display.
- More than one FT or RS in a room.

And known limits:

- The control loop is a plain PI controller with fixed values, which
  [may not fit your house](#the-control-values-may-not-fit-your-house).
- If an RS falls silent for 3 hours, its room gets the steady demand it needed before.
- Some RS units at times read registers `0x0320`-`0x0324`, for which no answer by the original CC
  has been seen. This code answers with a guess.

---

Copyright (c) 2026 Andreas Öhman. Licensed under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/); see `LICENSE-docs` one folder up. The code is under the [MIT License](LICENSE).
