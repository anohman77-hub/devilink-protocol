# DEVIlink CC / Danfoss Link CC - Functional Specification

What the Central Controller does, feature by feature. Each feature is described first as the user
sees it, then as it shows up on the radio, so this document can serve as the requirements baseline
for a replacement controller.

**How it was derived.** The functional requirements are derived from the **DEVIlink and Danfoss
Link operating manuals and installation manuals**. Wherever possible, each requirement was then
checked against the radio traffic of a reference installation, as decoded in the protocol
specification. Section 8 adds the product's software lineage and the alternatives to it, taken
from Danfoss's technical papers and from community sources.

Sources:

| tag | document |
|---|---|
| **[UG]** | *Danfoss Link - User Guide* (VASUA202 / VIOG102), the end-user manual |
| **[PS §n]** | [devilink-protocol-specification.md](devilink-protocol-specification.md), section *n*: live capture of the reference installation plus firmware analysis |
| **[§8.n]** | section 8 of this document: software version history, mode names and alternatives, cited where it settles a naming or version question |

Status marks, same meaning as in the protocol spec:

| mark | meaning |
|---|---|
| **confirmed** | seen on the radio from the reference installation |
| *documented* | stated in [UG] and not contradicted, but not seen on the radio |
| *inferred* | follows from the evidence but has not been proven directly |
| open | behaviour unknown, or the sources disagree |

**Scope.** This document covers what the CC does in normal use: control, scheduling, modes,
restrictions, monitoring and fault behaviour. It leaves out everything to do with setup and
installation: adding and removing devices, room creation, network test, installer/service menu,
heat-source configuration, and the inclusion and key-distribution handshake.

**Version note.** The reference unit is a **DEVIlink CC, Mk II, software 2.5.57**. [UG] describes
the later **Mk IV** (Wi-Fi, app, renamed modes). Features that exist only on Mk IV are marked
**Mk IV** and do not apply to the reference unit. Mode names differ between generations; both
are given (section 2.3).

---

## 1. System context

### 1.1 Actors

| actor | power | role |
|---|---|---|
| **CC - Central Controller** | mains | Z-Wave node 1 and primary controller. Touchscreen UI. Holds **all** room settings, schedules and modes, and runs the control loop. The only place where the system's logic lives. [PS §1] |
| **RS - Room Sensor** | 2 × AA | One per room. Measures room air temperature, shows it on a small display, has up/down buttons for the setpoint and a heat-stop button. Polls the CC; never addressed at will. [PS §1, §5.2] [UG] |
| **FT - Floor Thermostat / wireless relay** | mains | One per room. Switches the electric floor heating element, measures floor temperature, and acts as a Z-Wave repeater. It is a heat actuator with no control logic of its own: it heats in proportion to the demand value it receives. [PS §1] [UG] |
| **User** | - | Operates the CC touchscreen and the RS buttons. |
| **Phone app** | - | **Mk IV only.** Remote control of the CC over Wi-Fi. [UG] |

The two devices in a room never talk to each other. All traffic is between the CC and one device.
**confirmed** [PS §1]

### 1.2 Division of responsibility

| function | where it lives |
|---|---|
| Setpoints, limits, schedules, comfort/economy/away temperatures, modes, floor minimums, on/off, clock | **CC only.** None of these are transmitted, except the values the RS reads in order to show them. **confirmed** [PS §1] |
| Control loop: temperature error → heat demand | **CC only.** **confirmed** [PS §1, §6.1] |
| Room air temperature, battery level | measured by the RS, reported to the CC |
| Floor temperature | measured by the FT, read by the CC, passed on to the RS |
| Heat output | FT, driven by demand `0x701F` (0–255) |

### 1.3 Core principle

The CC does not send a target temperature to an FT. Whatever the user configures, the CC turns it
into an **effective target** for each room, compares that with the measured temperatures, and sends
only a **heat demand** (0–255) to the room's FT. Every feature in section 3 is ultimately a rule for
choosing that effective target, or for overriding demand. **confirmed** [PS §1, §6.1]

---

## 2. Data model held by the CC

### 2.1 Per room

| item | range / default | user-visible as | transmitted? |
|---|---|---|---|
| Room name | text | room list | no |
| Setpoint (current desired temperature) | 7.00–35.00 °C, 0.5 °C steps | "Customize Room" temperature; RS display | served to RS as `0x0301` (read-only to the RS; the RS can write a new value) |
| At Home (comfort) temperature | within limits | weekly schedule | no |
| Away/Asleep (economy) temperature | within limits | weekly schedule | no |
| Weekly schedule | per day, 30-minute resolution | schedule editor | no |
| Remembered setpoint during heat off | - | - | no; reappears on switch-on |
| Min / max setpoint limit | default 7.00 / 35.00 °C | Room Restrictions | served to RS as `0x0302` / `0x0303` |
| Local operation blocked | yes / no | Room Restrictions | served to RS as `0x03F0 = 1` |
| Heat-stop button allowed | yes / no | Room Restrictions | no; enforced by the CC |
| Room state | on / heat off / frost protection | room menu; RS display | `0x7003`, `0x03F0`, `0x50` flags |
| Minimum floor temperature | off, or °C | room settings | no |
| Control sensor | room sensor or floor sensor | thermometer icon vs house-floor icon | no |
| Last room temperature, battery level, last-seen time | - | room view, alarms | reported by RS |
| Last floor temperature | - | - | reported by FT; served to RS as `0x0304` |

### 2.2 House-wide

| item | user-visible as |
|---|---|
| Active special mode, with its parameters | Start screen: Vacation / At Home / Pause |
| Away (vacation) temperature | default 15 °C [§8.4] |
| Away start and end date/time | Vacation settings |
| Clock and date | Settings |
| Display and sound preferences | Settings |
| Wi-Fi credentials, app pairing | Settings (**Mk IV**) |
| Active alarms | alarm indication on the panel |

### 2.3 Mode names by generation

| Mk II 2.5.57 term (reference unit) | scope | Mk IV / [UG] term | radio signature |
|---|---|---|---|
| Comfort | per room | **At Home** | hold: `0x50` mode `0x02`, `0x03F0 = 2` |
| Economy | per room, scheduled | **Away/Asleep** | none (schedule-internal) |
| Away | house-wide, temperature + time window | **Vacation** | hold: `0x50` mode `0x02`, `0x03F0 = 2` |
| Frost protection | per room on 2.5.57 | **Pause** (house-wide in [UG]) | hold: `0x50` mode `0x02`, `0x03F0 = 2`, served setpoint 7.00 °C |
| Off | per room | heat stop | `0x7003 = 0x0100`, no lock |

Mapping per the Mk IV 4.0.12 release, which renamed the modes [§8.1]. The Frost protection ↔
Pause pairing is *inferred*: both drop the room to the lowest safe temperature, but [UG] presents
Pause as house-wide with a duration, while frost protection on the reference unit was applied to
individual rooms.

**Economy and Away differ in scope, which is easy to get wrong.** Economy is a per-room scheduled
setback; Away (Vacation) is one house-wide temperature with a start and end time. This follows
from cross-referencing the Mk IV rename against the community integrations of the Mk IV API
[§8.6], which expose a per-room At Home **and** Away/Asleep temperature but only **one** vacation
temperature for the whole CC. It agrees with the radio: an away test drove every room with a
single temperature. *inferred*

---

## 3. Functional requirements

Each requirement gives the expected behaviour, how it appears on the radio, and its sources.

### FR-1 Set a room's temperature from the CC

- The user selects **House control → Heating control → room** and sets the desired temperature.
  The room view also shows the measured room temperature when the room has an RS. *documented* [UG]
- The value is limited to the room's min/max limits (FR-8) and moves in **0.5 °C** steps.
  **confirmed** [PS §7.1, `0x0325`]
- The new value reaches the room's **FT on its next 4-minute poll**, not immediately. It reaches
  the **RS display** on the RS's next check-in. **confirmed** [PS §5.1, §6.2]

### FR-2 Set a room's temperature at the RS

- The user presses up/down on the RS. The RS writes the new setpoint (`0x0301`) to the CC within
  seconds, together with its current temperature and battery level. **confirmed** [PS §4, §5.2]
- The CC accepts the write as the room's new setpoint, constrained to the min/max limits, which
  the RS also applies locally. **confirmed** [PS §7.1]
- The CC **re-evaluates the room immediately** and sends a new demand to the FT out of band.
  Measured latency **0.7–5.0 s**, the same in both directions. **confirmed** [PS §6.2]
- Not allowed while the RS is locked (FR-8) or while a hold is active (FR-6). In the heat-off
  state the buttons wake the display but do not change the setpoint (FR-7). **confirmed** [PS §5.5, §5.6]
- The CC is the authoritative store. The RS keeps no setpoint of its own; it reads the value back
  from the CC. **confirmed** [PS §1]

### FR-3 Weekly schedule

- Each room can follow a weekly schedule that alternates two temperatures: **At Home**
  (comfort) and **Away/Asleep** (economy). *documented* [UG]
- Schedules are per room. They can be copied between rooms, and weekdays and weekends can have
  different periods. Periods are added, removed and moved with on-screen "period arrows".
  *documented* [UG]
- Period boundaries fall on **half hours**. **confirmed** from a test schedule with boundaries at
  0:30 / 6:00 / 10:00 / 15:30. The underlying storage is *inferred* to be a
  336-slot-per-week bitmap.
- The At Home and Away/Asleep temperatures may be set house-wide or per room. *documented* [UG]
- **The schedule runs entirely inside the CC.** Neither the schedule nor the comfort/economy
  temperatures are transmitted. A period switch shows on the radio only as a change in that room's
  FT demand, and only if the room is below the new target. **confirmed** [PS §1]

### FR-4 Local changes while a schedule is running

| situation | behaviour per [UG] (factory default) |
|---|---|
| Room not on a schedule | A local change is permanent. |
| Change during an Away/Asleep period | Treated as an exception. The room returns to the scheduled temperature at the next period change. |
| Change during an At Home period | Treated as an exception and not saved permanently. To change the At Home temperature permanently, the user edits it in the At Home / Away-Asleep temperature menu. |
| Installer option | The system can be set to remember local changes made during Away/Asleep periods. |

**Status: open for the reference unit.** The version history suggests that software 2.5.57
*does* carry a setpoint change into the next period of the same type ("Setpoint Memory" became
switchable only in 2.7.42, and Mk IV 4.0.36 changed the default to "not stored") [§8.2]. That
conflicts with the [UG] factory default above, which describes Mk IV. A passive test is given in
[§8.2].

### FR-5 Adaptive pre-heating ("forecast")

- With a schedule active, the CC learns how quickly each room heats up and starts reheating early
  enough to reach the At Home temperature **at** the start of the period, not after it. It also
  accounts for seasonal variation. *documented* [UG]
- Learning takes roughly the first one to two weeks after start-up. *documented* [UG]
- The feature is on by default. If it is disabled (service menu), reheating starts only when the
  comfort period begins. *documented* [UG]
- On the radio this is just demand rising before the period boundary. Not yet isolated in a
  capture. open

### FR-6 Special modes (manual holds)

All special modes are **holds**: they override the schedule and the room setpoint with a
CC-chosen target until they end. They share one radio signature and differ only in the internal
target temperature. **confirmed** [PS §5.5]

| mode ([UG] name / 2.5.57 name) | target temperature | duration | scope |
|---|---|---|---|
| **At Home** / Comfort | the room's At Home temperature, i.e. the setpoint | until the end of the current At Home period, or midnight at the latest | the rooms the user selects |
| **Vacation** / Away | one house-wide away temperature (default 15 °C) | user-chosen start and end date/time; can be cancelled early from the main screen | whole house |
| **Pause** / Frost protection | lowest safe temperature, 7.00 °C | one hour, or until switched off | whole house in [UG]; per room on the reference unit |

Required behaviour:

- **Vacation pre-return.** The system returns to the normal settings **ahead of** the end time, so
  the house is warm when the user gets back. *documented* [UG]. *inferred* to use the FR-5 forecast.
- **Vacation protection.** The low operating point avoids moisture and frost damage. *documented* [UG]
- **Ending a hold** restores the room's previous state exactly, including the user's own setpoint.
  Nothing latches. **confirmed** [PS §5.6]
- **Hold locks the RS.** While a hold is active the RS shows a lock icon and its buttons are
  disabled. **confirmed** [PS §5.5]
- **Holds suspend the floor minimum.** Under frost protection a floor below its minimum receives
  no heat. **confirmed** [PS §6.4]. *inferred* to apply to away as well.

Radio signature of every hold: `0x03F0 = 2` and `0x50` mode byte `0x02` served to the RS, with
`0x7003 = 0x0000` (the room stays on). Ending the hold sets both back to 0 room by room, over about
3 minutes. **confirmed** [PS §5.5, §5.6]

### FR-7 Heat off (heat stop) for a room

- **From the RS:** pressing the heat-stop button stops all heating in the room and blanks the
  display. Pressing it again turns heating back on and the display shows the room temperature
  again. Intended for airing a room. *documented* [UG]. Whether the RS reports this by writing
  `0x7003` has not been captured. open
- **From the CC:** the room can be switched off and on in its settings. **confirmed** [PS §5.6]
- While off:
  - demand is 0 **even when the room is below its setpoint** **confirmed**
  - the **floor minimum is ignored**: the floor gets no heat even below its minimum **confirmed**
  - the RS keeps reporting temperature and battery on its normal cycle **confirmed**
  - an RS button press lights the backlight and makes the RS fetch fresh state from the CC, but
    cannot change the setpoint **confirmed**
  - the CC serves 7.00 °C as the setpoint and **keeps the user's setpoint internally** **confirmed**
- Switching on restores the remembered setpoint exactly, in the next block the RS reads.
  **confirmed** [PS §5.6]
- The heat-stop button can be disabled per room (FR-8).

Radio signature: `0x7003 = 0x0100`, `0x03F0 = 0`, `0x50` byte 6 = 1, `0x50` mode byte = 0.
**confirmed** [PS §5.6]

> Heat off and frost protection both serve a 7.00 °C setpoint, but they are different states.
> Off means not heated at all, with a blank display and no lock. Frost protection is a hold at
> 7 °C, with the temperature and a lock icon on the display. The section 4 matrix lists the
> discriminators.

### FR-8 Room restrictions (tamper-proof lock)

Under **Customize Room → Room Restrictions** *documented* [UG]:

| restriction | effect | transmitted? |
|---|---|---|
| **Min / max temperature** that can be set locally | RS buttons stop at the limits | yes: `0x0302` / `0x0303`, served to the RS. Changed live from 7→8 °C and 35→34 °C. **confirmed** [PS §7.1] |
| **Block local operation** entirely | RS shows a lock icon; buttons do nothing | yes: `0x03F0 = 1`. **confirmed** [PS §1, §7.1] |
| **Disable the heat-stop button** | RS cannot switch the room off | no; enforced by the CC. The RS still reads `0x03F0 = 0`. **confirmed** [PS §1] |

The general rule: a restriction the RS must enforce itself (limits, full lock) is transmitted; one
the CC can enforce by rejecting the request (heat-stop) is not. **confirmed** [PS §1]

Locking only affects the RS. The room keeps heating normally. **confirmed** [PS §7.1]

### FR-9 Minimum floor temperature

- Each room can have a minimum floor temperature. The CC reads the FT's floor temperature (`0x0304`)
  and raises demand to keep the floor at or above that minimum, even when the room air is
  already at its setpoint (e.g. to keep a tiled floor warm to the touch). **confirmed** [PS §6.4]
- The setting lives only in the CC. The FT configuration block is identical in every room.
  **confirmed** [PS §6.4]
- It applies **only while the room is in normal operation**. Heat off and frost protection both
  suspend it. Back in normal operation it takes effect again on the next cycle. **confirmed** [PS §6.4]
- There is no setting that stops room heating but keeps floor protection. The way to get that
  result is a low setpoint with the floor minimum left in place. **confirmed** [PS §6.4]

### FR-10 Room or floor sensor control

- A room is controlled from either the RS air temperature (shown as a thermometer) or a floor
  sensor embedded in the screed (shown as a thermometer in the floor of a house), as set up for
  that room. *documented* [UG]
- The reference installation uses RS air temperature as the control variable, with the FT floor
  sensor used for the floor minimum (FR-9) and for display. Floor-sensor-only control has not been
  observed. open

### FR-11 Heat demand control

- For each room the CC computes demand `0x701F` (0–255) from the effective target and the measured
  temperatures, and writes it to the FT. **confirmed** [PS §6.1]
- Demand is proportional rather than on/off. A ~1.1 °C deficit gave 144; deficits of 2.6 °C or
  more saturate at 255; a room at or above target gets 0. **confirmed** [PS §6.1]
- **When the CC writes a new demand:**

  | trigger | latency |
  |---|---|
  | regular cycle | every **4 minutes** per FT |
  | RS reports a setpoint change | immediately, **0.7–5.0 s** |
  | change made on the CC (on/off, floor minimum, mode) | next 4-minute slot |

  **confirmed** [PS §5.1, §6.2]
- Each cycle also reads back the FT's floor temperature and status (`0x0304`, `0x03F0`, `0x7019`).
  **confirmed** [PS §5.1]
- The effective target is chosen by precedence, highest first:

  1. **Heat off** → demand 0, floor minimum ignored
  2. **Hold** (frost / away / comfort) → the hold's target, floor minimum ignored under frost
  3. **Local override** (FR-4) → the RS-set value, until it expires
  4. **Schedule** → At Home or Away/Asleep temperature for the current period, brought forward by
     the forecast (FR-5)
  5. **No schedule** → the room setpoint

  On top of 3–5, the **floor minimum** (FR-9) can raise demand.

  This ordering is *inferred*: it is consistent with every observation in [PS §5.5, §5.6, §6], but
  only the off-vs-hold and hold-vs-floor-minimum interactions were tested directly.

### FR-12 Display data served to the RS

The RS shows what the CC serves it. The CC does not push changes to it. It answers when the RS
polls, which keeps the RS's battery use low. **confirmed** [PS §1, §6.2]

| RS shows | source register |
|---|---|
| desired temperature (setpoint) | `0x0301` (and mirror `0x0305`) |
| local limits | `0x0302`, `0x0303` (mirrors `0x0306`, `0x0307`) |
| lock icon / buttons disabled | `0x03F0` ≠ 0, or `0x50` mode `0x02` |
| blank display (off) | `0x7003 = 0x0100`, `0x50` byte 6 bit 0 |
| floor temperature | `0x0304`, and the `0x50` push |
| setpoint step | `0x0325` = 0.50 °C |

- The RS polls with a short routine block (writes temperature and battery, reads state), and with a
  full 15-register block when it needs to refresh its display, for example after a button press or a
  state change on the CC. **confirmed** [PS §5.2]
- A change made on the CC therefore shows up on the RS at its next check-in, up to 30 minutes later.
  The CC sets the interval (FR-16). **confirmed** [PS §5.2]
- Additional RS icons per [UG]: low battery, and "shown during network test" (out of scope).

### FR-13 Room monitoring

- The CC shows each room's measured temperature (from the RS) on the room view. *documented* [UG]
- The CC keeps the most recent RS and FT readings. Each reading is treated as valid until the next
  one arrives, up to 30 minutes later for an RS. **confirmed** [PS §5.2]
- An RS checks its air every 5 minutes, and reports early if it has moved 0.20 °C or more since its
  last report. So the air in a silent room is within 0.20 °C of the last reading. *inferred* [PS §5.2]
- Readings outside 7.00–35.00 °C are sentinels or corruption, not measurements, and must be
  discarded. Every frame must pass its MAC check before its values are used. **confirmed** [PS §4, §7]

### FR-14 Alarms

| alarm | trigger | status |
|---|---|---|
| **Low battery** | an RS's battery is nearly empty, raised well before it is completely flat. The RS reports `0x030F` as a percentage; the threshold is unknown | *documented* [UG]; battery level **confirmed** [PS §7.1] |
| **Device not responding** | a room unit has not been heard from in **90 minutes**. The panel shows which device or room is affected | *documented* [UG] |
| Device alarm on a room unit | the unit shows an alarm icon and the user is referred to the panel | *documented* [UG] |

### FR-15 Degraded operation

| situation | required behaviour | status |
|---|---|---|
| **RS battery about to run out** | the unit sets the room to a fixed safe temperature before it dies. The value is not documented | *documented* [UG] |
| **RS lost or damaged** (room temperature unknown) | for floor heating the CC "turns up the heat" without trying to hold a specific temperature, and raises the 90-minute alarm. The system does not lose any settings | *documented* [UG]; not observed |
| **Unit temporarily without power** | nothing is forgotten; it resumes on return | *documented* [UG] |
| **CC absent** (powered off or crashed) | FTs **stop heating**: they do not keep the last demand and have no local fallback. Floor minimums stop as well. RS units retry about 3× as often, which costs battery | **confirmed** [PS §9.1] |
| **CC returns** | it first writes demand 0 to **every** FT, then works out real values. It does not replay old demand values | **confirmed** [PS §9.1] |
| **Power cut to the CC** | a short cut has no effect. A cut longer than **8 hours** may require resetting the date and time; all other settings and devices are kept. The network may respond slowly for a while as it re-forms | *documented* [UG] |
| **CC boot** | takes about 3–4 minutes before any radio traffic, then walks every node with an initialisation burst before starting the normal cycle | **confirmed** [PS §5.3] |

### FR-16 Periodic housekeeping

- Every **4 hours**, counted from boot, the CC writes `0x7019` to every FT. **confirmed** [PS §5.3]
- Once per boot, it writes `0x0320`/`0x0321` to every RS. **confirmed** [PS §5.3]. Both are times in
  seconds [PS §5.2]:
  - `0x0320` = 1800, the **report interval**: how long after its last report an RS sends the next.
    **confirmed**
  - `0x0321` = 300, the **measuring interval**: how often it checks for a change of 0.20 °C, which it
    reports early. *inferred*
- A replacement controller should write both at boot too. An RS keeps its values while the CC is away.

### FR-17 Settings

Under **House control → Settings**, *documented* [UG]:

- date and time
- display appearance
- sound
- Wi-Fi network and password, with a check mark on the globe icon once connected (**Mk IV**)

### FR-18 Remote access and updates - **Mk IV only**

- The CC can be paired with the Danfoss Link app (iOS/Android), which uses the same icons as the
  panel. *documented* [UG]
- With Wi-Fi enabled, the CC downloads and installs software updates automatically. *documented* [UG]
- Not present on the reference Mk II unit, which has no network connection. It is listed here only
  so that the feature list is complete.

### FR-19 User interface conventions

*documented* [UG]

- Touchscreen. The top of each screen shows where the user is in the menu structure.
- Fixed keys: **Back** (bottom left, one level up), **Undo / X** (reverts the last change), and
  **Help / ?** (bottom right, help for the current screen).
- Start screen: **Start a special mode** (Vacation, At Home, Pause),
  **Heating control and settings**, **House control**. The idle display shows the date and time.

---

## 4. Room state matrix

The states a room can be in, and how each one appears to the user, to the heating and on the
radio. **confirmed** except where marked [PS §5.5, §5.6, §6.4]

| | **Normal** (schedule or manual) | **Hold** (comfort / away / frost) | **Heat off** | **RS locked** (Room Restrictions) |
|---|---|---|---|---|
| Effective target | setpoint or scheduled temperature | hold temperature | none | as Normal |
| Demand | computed | computed against the hold target | 0 | computed |
| Floor minimum | applied | ignored (frost **confirmed**; others *inferred*) | ignored | applied |
| RS display | temperature + setpoint | temperature + hold target, **lock icon** | **blank**; lights on a button press | lock icon |
| RS buttons | change the setpoint | disabled | wake the display only | disabled |
| `0x7003` | `0x0000` | `0x0000` | `0x0100` | `0x0000` |
| `0x03F0` | 0 | 2 | 0 | 1 |
| `0x50` byte 6 / byte 9 | 0 / 0 | 0 / 2 | 1 / 0 | 0 / 0 *inferred* |
| Served `0x0301` | user setpoint | hold target (7.00 under frost) | 7.00 | user setpoint |
| On leaving the state | - | previous state and setpoint restored | remembered setpoint restored | - |

---

## 5. Timing summary

| behaviour | value | status |
|---|---|---|
| FT poll and demand write | every 4 min per FT | **confirmed** |
| Demand reaction to an RS setpoint change | 0.7–5.0 s | **confirmed** |
| Demand reaction to a CC-side change | ≤ 4 min (next slot) | **confirmed** |
| RS report interval | 30 min, set by the CC (`0x0320`). Once seen at 67–115 s | **confirmed** |
| RS early report | after a change of 0.20 °C, checked every 5 min (`0x0321`) | *inferred* |
| RS retry rate without a CC | ~3× normal | **confirmed** |
| Device-missing alarm | 90 min | *documented* |
| `0x7019` sweep | every 4 h from boot | **confirmed** |
| CC boot until first radio traffic | ~3–4 min | **confirmed** |
| Schedule resolution | 30 min | **confirmed** |
| Setpoint resolution | 0.5 °C | **confirmed** |
| Setpoint range | 7.00–35.00 °C (default limits) | **confirmed** |
| At Home hold end | end of At Home period, or midnight | *documented* |
| Pause duration | 1 h, or until switched off | *documented* |
| Clock lost after a power cut of | > 8 h | *documented* |
| Forecast learning period | ~1–2 weeks | *documented* |

---

## 6. Traceability: feature → what crosses the radio

| feature | transmitted | CC-internal only |
|---|---|---|
| FR-1/2 setpoint | `0x0301` (RS → CC write; CC serves it on read) | - |
| FR-3/4/5 schedule, overrides, forecast | - | everything |
| FR-6 holds | `0x03F0 = 2`, `0x50` mode `0x02`, served target | mode type, target, duration, vacation window |
| FR-7 heat off | `0x7003`, `0x50` byte 6 | the remembered setpoint |
| FR-8 restrictions | `0x0302`, `0x0303`, `0x03F0 = 1` | heat-stop permission |
| FR-9 floor minimum | `0x0304` (floor reading) | the minimum value |
| FR-11 control | `0x701F` demand; `0x0304`, `0x7019` read back | the algorithm, its gains, the forecast model |
| FR-13/14 monitoring and alarms | `0x0300`, `0x030F` | thresholds, last-seen timers |
| FR-17/18/19 settings, app, UI | - | everything |

A replacement controller must implement the whole "CC-internal" column itself. None of it can be
read back from the devices. **confirmed** [PS §1]

---

## 7. Danfoss Link family features outside DEVIlink scope

[UG] also covers devices that are not in a DEVIlink electric floor heating installation. They are
listed so that the boundary is explicit:

| feature | device | note |
|---|---|---|
| Radiator valve control, child lock, low-battery and no-connection icons | living connect® TRV | hydronic radiators |
| Weekly valve exercise, Thursdays 11:00 | living connect® | |
| Open-window detection: heat off for 30 min, applied to every radiator in the room | living connect® | |
| Continues at the last known setpoint if the CC is lost | living connect® | in contrast to the DEVIlink FT, which stops heating |
| Two thermostats in one room synchronise; an RS takes over control from them | living connect® + RS | |
| Hydronic manifold control | Danfoss Link HC | |
| On/off timer control of sockets and panels ("Control on/off" menu) | Link HR / PR relays | products discontinued |
| Signal repeater | CF-RU | on DEVIlink, mains FTs do this job |
| Ventilation, heat source integration | Danfoss Air, heat pumps, boiler relay | |
| External away input | Link SCM | toggles Vacation/Away from a dry contact; supported from 2.5.57 [§8.4] |

---

## 8. Product lineage and alternatives

Nothing in this section comes from radio capture unless it says so. Each claim is taken from a
Danfoss document (*documented*), from a named community source, or is marked *inferred*.
**confirmed** is used only for what was checked against the firmware image or the radio.

### 8.1 Software lineage: DEVIlink CC → Danfoss Link CC

The DEVIlink CC and the Danfoss Link CC Mk II are one product line. Danfoss's technical paper on
software versions describes 2.1.35 as "the initial Danfoss Link™ CC software - supports all
features from the original Devilink™ software": the Link CC Mk II continued the DEVIlink CC's
version numbering on the same hardware. *documented*

The 2.7.42 firmware image agrees. It carries boot splash images for four brands (Devi, Danfoss,
Deleage and Thermia), one of which is selected at runtime, and the firmware archive is named
`dlcc 2.7.42.tar`: **d**evi**l**ink **cc**. **confirmed**

The 2.x releases:

| version | date | changes |
|---|---|---|
| 2.1.35 | 01-12-2010 | initial; "supports all features from the original Devilink software"; control of Connect TRVs, Link HC, Repeater CF-RU; Danfoss Design Line default skin |
| 2.3.27 | 04-10-2011 | Austria/Belgium/Switzerland country list; Flush function (forces Connect and TWA actuators fully open to purge air); Thermia and Danfoss heat pumps via DCM02 (086L0474); Link BR (Boiler Relay) automatic on/off only |
| 2.4.51 | 20-03-2012 | **Link BR with TPI control: "a duty cycle is calculated by the Danfoss Link™ CC and is used to control the boiler"**; stricter network test; disable rooms for cooling via Link HC; user-selectable HC load management "Spreading"/"Stacking"; Turkey |
| **2.5.57** | 12-06-2012 | **the reference unit.** Remote sensor support (temperature control using Connect + Link RS "configured for special heating needs"); **External Away via Link SCM** (section 8.4); Away suitcase icon hidden after 10 min |
| 2.7.42 | 01-02-2014 | last Mk II release. Visible/Covered radiator prompt (Trench retired, migrated on upgrade); Moderate/Quick heating control prompt; improved room sensor application; improved network test algorithm; **Setpoint Memory** (section 8.2); Italian |

Later hardware, for orientation:

- **Mk III** 3.0.12 (09-09-2013): "new faster hardware with USB-port for software upgrades".
- **Mk IV** 4.0.12 (01-07-2015): Wi-Fi module, app connectivity, Living Zone, and the renamed
  modes of section 2.3. Mk IV 4.0.42 removed the ability to downgrade to 3.x. The current Mk IV
  release is 4.2.1797 (28-02-2025).

### 8.2 Setpoint Memory is version-gated

This bears directly on FR-4. Verbatim, from the 2.7.42 release notes:

> "Added set-point functionality, so the user can select whether or not a change to a set-point
> in economy and/or comfort modes should be saved for next economy/comfort period in the room."

Mk III 3.0.12 calls the same feature "Setpoint Memory functionality". What 2.7.42 adds is **the
choice**, so on 2.5.57 the behaviour is fixed.

Which way it is fixed follows from Mk IV **4.0.36** (19-10-2015):

> "Changing actual set-point now only affects current period and is not stored"

This is phrased as a *change*, so the default before it was **stored**.

> ***inferred*: on 2.5.57 a setpoint change carries over into the next comfort/economy period,
> with no option to disable it.**

Mechanism: the comfort temperature **is** the setpoint the CC serves as `0x0301`, while the
schedule and the comfort/economy temperatures are CC-internal and never transmitted (FR-3). So
the CC holds a scheduled comfort temperature internally, and Setpoint Memory decides whether a
manual change writes back to it.

**Why it matters:** anything that changes setpoints automatically (a price-driven optimiser, for
example) would then permanently rewrite the room's comfort temperature with every change. The
schedule would drift instead of returning to its baseline.

**Test.** Set a schedule with clearly different comfort and economy temperatures, change the
setpoint in the middle of a comfort period, and watch which `0x0301` the CC serves the RS at the
next comfort boundary. The test is passive.

### 8.3 Upgrading 2.5.57 → 2.7.42

The 2.7.42 image can still be downloaded from Danfoss (section 8.7). For a floor-heating
installation the upside is thin: of 2.7.42's six changes, two are radiator-only, one is a
language, and only Setpoint Memory and the "improved room sensor application" touch floor
heating.

Against it:

- **Probably one-way.** No 2.5.57 image was found for download, so a way back is not assured.
- **Both 2.4.51 and 2.7.42 made the network test stricter.** An upgrade could start failing
  marginal links that pass today.
- Everything in the protocol specification was observed on 2.5.57 and would need re-confirming.

In its favour: the XTEA-CBC-MAC algorithm found in `HECTArch.dll` of the **2.7.42** image
validates live **2.5.57** traffic, so the MAC is unchanged between those releases
[PS §8]. **confirmed**

**A lead into the control algorithm.** The 2.4.51 entry says the CC *computes a duty cycle* for
the boiler relay (TPI). That code is in this firmware, and it is plausibly the same
`RegulationEngine` machinery that produces the 0-255 FT demand. To model how the CC turns a
temperature error into demand (FR-11), the boiler relay path may be the easier entry point. open

### 8.4 External Away via Link SCM

**What the SCM is.** The **Danfoss Link™ SCM (Simple Communication Module)**, code **014G0105**:
230 V AC mains-powered, 868.42 MHz, the same band as the rest of the network. Its only job is to
switch the house-wide Away function on the CC. Sold in some markets as "SCM (Butler)".
*documented*

It has a **dry-contact input**. Per the Danish installation guide, "the on/off device must be
connected to the SCM via its **NC and COM** connectors", and the product sheet adds that "other
ON/OFF devices; sensors, manual switches, etc. can also be connected". The intended inputs are an
alarm panel being armed, a key switch by the front door, or an occupancy sensor: the away
*decision* is made outside the Danfoss system and the SCM carries it in over radio. *documented*

**The product sheet gives a minimum CC software version: "Correct version: 2.5.57 or higher."**
That is why the feature appears in the 2.5.57 release notes. *documented*

It is a first-class node type in the CC firmware: the English localization file maps
`IDS_NODETYPE_SIMPLE_COMMUNICATION_MODULE` to `"SCM"`, alongside `RS`, `FT`, `FTS`, `OS`, `PR`,
`HR`, `wRA`, `lc` (TRV ×3), `TWA`, `HC`, `RU`, `CM`, `HP`, `BR` and `dev` (generic).
**confirmed**

**What "Away" means here.** The SCM switches the **house-wide Vacation/Away hold**, not the
per-room economy setback (section 2.3). The away temperature is set only on the CC; the default
is **15 °C**. *documented*

What it is useful for:

- **As a control input: little.** One bit, whole house, one temperature. It cannot express a
  per-room target.
- **As a lead into the protocol: modestly.** It is a documented second **node → CC** write path
  besides the RS's `0x0301` (FR-2), and evidence that the CC is *designed* to accept state
  changes from nodes. In the firmware, the SCM is handled on the .NET side: `CCForms.dll` and
  `CCInterface.dll` both reference it, while `HECTArch.dll` and `ZM2102Driver.dll` do not. Its
  radio command has not been decoded. open
- **As a safety interlock: genuinely useful.** For any add-on controller that drives the CC, a
  dry contact held closed by a watchdog makes a hardware fallback: if the add-on hangs or
  misbehaves, the contact opens and the stock CC takes the house to the away temperature with no
  add-on software in the path. It protects against runaway cost and overheating, not against an
  under-heated house: 15 °C is a floor, not normal service. *inferred*

### 8.5 Connect radiator thermostats, Z-Wave, and why it does not apply to DEVIlink

Some Danfoss **radiator** thermostats speak standard Z-Wave and can be used with third-party
controllers. Danfoss's technical paper (*Overview of Danfoss Link™ and Connect software
versions*, "Overview of differences between Connect and Connect Z") lists:

| feature | old 014G0002 | new 014G0002 | Connect Z **014G0012 / 13** |
|---|---|---|---|
| SW version | **2.06** | 3.02 / 3.04 / 4.02 | 2.50 / 2.51 / 1.00 / 1.01 |
| **Z-wave protocol** | **Yes** | No | Yes |
| Controlled by Danfoss Link CC | Yes | Yes | No |
| Controlled by 3rd party | Yes | No | Yes |
| Hidden radiator application | No | Yes | No |
| Temperature control algorithm | Good | Better | Better |

From the same paper's Connect version history:

> **Version 2.06**, 11-03-2011: "The initial software for Connect - can be controlled by Danfoss
> Link™ CC or by a 3rd party Z-wave controller."
>
> **Version 3.02**, 25-05-2012: "Standard Z-wave functionality removed, meaning that Connect no
> longer can be controlled by a 3rd party controller."

Also from the paper: "The first batches of Connect are marked with SW 1.06, but the software
version is actually version 2.06." A unit **labelled 1.06 is a 2.06 unit**.

So there are two separate products, not one:

- **old 014G0002 @ 2.06**: the only dual-mode unit Danfoss shipped, working with both a Link CC
  *and* a third-party controller;
- **Connect Z 014G0012 / 014G0013**: standard Z-Wave, but **cannot talk to a Link CC at all**.
  Danfoss confirmed the split in openHAB thread 34263, post #6, and the vindvejr review notes
  independently that 014G0013 "cannot communicate with Link CC".

**There was never a standard-Z-Wave FT or RS.** The paper's version history covers Link CC Mk II,
Mk III and Mk IV, Connect, Connect Z and Eco, and that is the complete list. FT and RS have no
software-version section and never appear with a Z-Wave yes/no column; they appear only in the CC
compatibility matrix. *documented*

**Where DEVIlink departs from standard Z-Wave.** The openHAB Z-Wave binding maintainer described
the post-3.02 Connect as "still Z-Wave - it's just a proprietary command class", and those units
are still detected by a stock controller. DEVIlink is built the same way: its link layer is
standard Z-Wave, with the standard checksum [PS §2.1], and the proprietary part sits above it,
in a `0x91` payload with its own MAC [PS §3, §8]. A third-party controller needs that layer and
the installation's network key to operate DEVIlink devices. **confirmed**

### 8.6 The official alternative: Link CC Wi-Fi

The **Danfoss Link CC Wi-Fi (014G0288)** is the later version of the CC, with Wi-Fi and a phone
app. The DEVI-branded **DEVIlink CC Wi-Fi (140F1135)** is the same hardware, per retailer
cross-referencing (*inferred*: retailer listings, not a Danfoss document).

**It has no official API, and every working integration goes through Danfoss's cloud relay, even
for a CC on your own LAN.**

| | |
|---|---|
| public/documented API | none |
| Amazon Alexa | supported, Link CC Mk IV only; voice-level, not programmatic |
| HomeKit, IFTTT, SmartThings, Google Assistant | explicitly **not** supported, per Danfoss's FAQ |
| product status | 014G0288 is marked **discontinued** in Danfoss's store; Danfoss states that new development happens on the Ally platform |

**The unofficial route is the CC's internal REST API,** reachable only through the cloud:

| | |
|---|---|
| transport | Trifork **Secure Device Grid**: mTLS to `mdg-danfoss.hosted.trifork.com:443`, then an end-to-end tunnel to the CC, protocol `cc_json` (2-byte length-prefixed JSON frames carrying REST calls) |
| LAN path | port **14641** exists in the firmware but **is not bound** on firmware 4.2.1797. Cloud only |
| crypto | ECDSA on **brainpoolP320r1** with explicit curve parameters, which stock OpenSSL will not do; projects ship a patched OpenSSL 1.1.1w or a custom TLS stack |
| pairing | a one-time **PACE** exchange, authenticated by a 5-digit code shown on the CC's touchscreen. Codes beginning `0000` (LAN pairing) are unsupported |
| identity | client certificate and key generated locally; the peer ID is the certificate's Subject Key Identifier |
| known endpoints | `/api/rooms`, `/api/modes`, `/api/settings/temperature`, `/api/onoffdevices`, `/api/system/{status,info,apiversions}`, `/api/alarms`, `/api/zones/living` |
| writable | per-room setpoint; per-room mode (Schedule/Manual); At Home and Away temperatures; house mode (`AtHome`/`Vacation`/`Pause`/`Boost`); on/off plugs |
| poll rate | 60 s default, 20 s minimum; **every poll goes through the cloud** |
| hard limit | **one connection per identity**: the phone app and an integration disconnect each other unless a second identity is paired |
| example write | `PUT /api/modes/pause` with `{"type":"Pause","state":"Active"}` |

Community projects, roughly in order of maturity:

- [Ole-JH/ha-danfoss-link](https://github.com/Ole-JH/ha-danfoss-link): the most complete, with
  a custom TLS stack. Lists Link **RS** and **FT** support, so DEVIlink rooms are covered. States
  that the CC "closes all LAN ports and only talks to the relay". Does **not** expose floor
  temperature, and lists "floor heating limit" as unsupported.
- [leifnel/danfoss-link-mqtt](https://github.com/leifnel/danfoss-link-mqtt): Python with MQTT
  Discovery. Setpoint writes are verified by reading back; `DANFOSS_ALLOW_WRITES=false` is a kill
  switch. Tested against Link CC Mk 4.1, firmware 4.2.1724, only.
- [nimnull/danfoss-link](https://github.com/nimnull/danfoss-link): runs Danfoss's own Lua bytecode
  (extracted from the app) on Lua 5.1, bridged over MQTT. The best protocol documentation of the
  three.
- [dfhdsrfjgdf/ha-danfoss-link](https://github.com/dfhdsrfjgdf/ha-danfoss-link): reuses the
  Android app's exported client certificate.
- [michaelflarsen/danfosslink-in-HA](https://github.com/michaelflarsen/danfosslink-in-HA): the
  simple route, Link CC → Alexa → Node-RED → Home Assistant. No certificates needed.

**Limits of this route for floor heating:**

- **A cloud dependency for a discontinued product.** The relay is a single point of failure, and
  Danfoss has no commercial reason to keep it running.
- **No floor temperature.** No integration exposes it, and in a floor-heating house the slab
  temperature (`0x0304`) is the variable that matters most.
- **No demand.** There is no `0x701F` readout, so what the FTs actually do cannot be seen.
- **Every FT and RS must be re-paired** to the new CC.
- A round trip of 20-60 s through the cloud, against seconds locally.

**The local alternative.** The same control is available on the DEVIlink network itself. An RS
writes `0x0301` to the CC on a button press, and the CC reacts within 0.7-5 s (FR-2). A device
that writes `0x0301` the same way gets the CC's own schedule store, control loop and floor
protection, and needs to supply only setpoints, in the same 0.5 °C steps the cloud API offers.
Open before relying on it (section 9):

1. Does the CC accept an **unsolicited** `0x0301` write, or only inside an RS-initiated
   exchange? Every captured write arrives inside one.
2. Does the real RS re-send the user's value and undo the injected one?
3. Two nodes claiming the same ID: the real RS must be suppressed or raced.
4. **Setpoint Memory** (section 8.2): injected setpoints may permanently rewrite the schedule.

### 8.7 External links

**Danfoss documents**

- [**Technical Paper - Overview of Danfoss Link™ and Connect software versions**](https://assets.danfoss.com/documents/latest/468982/AM193786404979en-001101.pdf)
  (`AM193786404979en`, rev 02/2025): the source of every version table in sections 8.1 and
  8.5. Its text layer shears the table columns under `pdftotext -layout`; use `pdftotext -raw`.
  [Third-party mirror](https://www.allategeszsegugy.hu/custom/eurovet/image/data/srattached/a6038fd39eadc47096ad42a17cb493e4_Danfoss%20Link%20and%20Connect%20software%20versions.pdf)
- [Danfoss Link™ SCM product sheet](https://frigo-ve.hr/Documents/product_document/92757/Slike_014g0100_ai095786467132en-020101.pdf):
  014G0105, minimum CC software 2.5.57, away default 15 °C
- [Danfoss Link™ SCM installation guide (Danish)](https://efobasen.efo.no/storage/assets/279/usermanual/Danfoss-Link%20SCM%20Dansk.pdf):
  NC/COM dry-contact wiring. [Second copy](https://ugov.ua/docs/download/589/f.file/) ·
  [docplayer copy](https://docplayer.dk/23423463-Making-modern-living-possible-danfoss-link-scm-simple-communication-module-installationsvejledning-danfoss-heating-solutions.html)
- [Link CC installation guide](https://assets.danfoss.com/documents/latest/30185/AN020186405358de-000101.pdf) ·
  [Link CC manual (manualslib)](https://www.manualslib.com/manual/1098660/Danfoss-Link-Cc.html) ·
  [DEVIlink FT datasheet](https://assets.danfoss.com/documents/latest/62114/AQ000086454476de-010201.pdf) ·
  [DEVIlink CC controls document](https://assets.danfoss.com/documents/latest/78738/AI164886471572en-010103.pdf) ·
  [Danfoss Link heating control application guide (DE)](https://assets.danfoss.com/documents/latest/89422/AB137686407588de-000401.pdf)
- [Danfoss Link FAQ: no HomeKit / IFTTT / SmartThings / Google Assistant](https://www.danfoss.com/fr-fr/service-and-support/fix-and-troubleshooting/heating-support-for-homeowners/faq-danfoss-link/)
- [Danfoss Alexa quick guide](https://assets.danfoss.com/documents/56429/BC289670029936da-DK0101.pdf) ·
  [Alexa FAQ](https://linkapp.danfoss.com/)
- [014G0288 in the Danfoss store, marked discontinued](https://store.danfoss.com/en/Danfoss-Link%E2%84%A2,-Central-controller,-Power-supply:-PSU,-Number-of-radiator-thermostats-(incl-):-3/p/014G0288)
- [Danfoss Link support hub](https://www.danfoss.com/en/products/dhs/smart-heating/solutions/danfoss-link/)
- CC firmware download: `assets.danfoss.com/software/latest/368776/ID481346331042-0101.zip`
  (the `-0101` and `-0201` zips are byte-identical; both contain `dlcc 2.7.42.tar`)

**Community sources**

- [openHAB thread 34263, "Danfoss living connect, new proprietary z-wave binding"](https://community.openhab.org/t/danfoss-living-connect-new-proprietary-z-wave-binding/34263):
  post #3 ("just a proprietary command class"), post #6 (Danfoss's reply on 014G0013 vs
  014G0002), [post #97](https://community.openhab.org/t/danfoss-living-connect-new-proprietary-z-wave-binding/34263?page=5)
  (reported-working firmware list: 014G0002 @ 2.06; 014G0012 @ 2.50/2.51/1.00; 014G0013 @ 1.01)
- [vindvejr, Danfoss Living Connect review](https://techblog.vindvejr.dk/?p=166): the 2.06 /
  3.02 history, 014G0013 "cannot communicate with Link CC", Link CC ports all closed
- [Fibaro forum, "Danfoss Living Connect FW 3.02 loose Z-Wave compatibility!!"](https://forum.fibaro.com/topic/12005-danfoss-living-connect-fw-302-loose-z-wave-compatibility/)
- [Home Assistant community, Danfoss Link compatibility](https://community.home-assistant.io/t/danfoss-link-compatibility/139248)
- The integrations listed in section 8.6, and
  [JonasPed/danfosslink2mqtt](https://github.com/JonasPed/danfosslink2mqtt) (current status
  unverified)

**Z-Wave link layer**

- [Fouladi & Ghanoun, Security Evaluation of the Z-Wave Wireless Protocol](https://www.neominds.org/download/zwave_wp.pdf):
  the G.9959 checksum routine, seed `0xFF`, XOR each byte
- [AFIT thesis, A Practical Wireless Exploitation Framework for Z-Wave Networks](https://apps.dtic.mil/sti/tr/pdf/AD1054454.pdf):
  the same checksum, and R2 PHY detail
- [Silicon Labs APL13031, Z-Wave Networking Basics](https://www.silabs.com/documents/public/application-notes/APL13031-Z-Wave-Networking-Basics.pdf)
- [Felbs/zwave-sdr](https://github.com/Felbs/zwave-sdr): Z-Wave R2 decode and transmit from an SDR
- [yepher/RaZBerry](https://github.com/yepher/RaZBerry): note that its checksum is the *Serial
  API* one (XOR then invert), **not** the radio link-layer checksum

**Apps:** [Danfoss Link™ on Google Play](https://play.google.com/store/apps/details?id=com.danfoss.linkapp) ·
[on the App Store](https://apps.apple.com/gb/app/danfoss-link/id958847668)

---

## 9. Open points

1. **Setpoint Memory on 2.5.57** (FR-4): does a local change carry over into the next period of the
   same type? [UG] and section 8.2 disagree. A passive test is possible.
2. **Heat-stop on the RS** (FR-7): which register the RS writes when its own heat-stop button is
   pressed (*inferred* `0x7003`), and how the CC rejects it when heat-stop is disabled.
3. **Forecast / pre-heat** (FR-5): not yet isolated in a capture. The control model behind demand
   (FR-11) is not fully characterised.
4. **RS-lost and battery-dying fallbacks** (FR-15): documented in [UG] but never observed. The
   fallback temperature is unknown.
5. **Pause vs frost protection scope** (section 2.3): house-wide with a duration in [UG], per room on
   the reference unit.
6. **Low-battery alarm threshold** (FR-14).
7. **Floor-sensor-only control mode** (FR-10): not present in the reference installation.
8. **The second register bank** `0x0305`–`0x0307`, where the RS's 0.20 °C threshold comes from, and
   why the CC once put its RS units on short report intervals [PS §7, §11].
9. **Injected setpoints** (section 8.6): does the CC accept an unsolicited `0x0301` write, does
   the real RS undo it, and how is the address collision handled?
10. **The SCM's radio command** (section 8.4): to be found in `CCForms.dll` / `CCInterface.dll`.
11. **Control algorithm** (section 8.3, FR-11): does the boiler relay's TPI duty-cycle code share
    `RegulationEngine` with the FT demand computation?
12. **Firmware downgrade** (section 8.3): is a 2.5.57 image obtainable, i.e. is a 2.7.42 upgrade
    reversible?

---

Copyright (c) 2026 Andreas Öhman. Licensed under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/); see `LICENSE-docs`. Quotations from Danfoss and DEVI documents remain the property of their owners.
