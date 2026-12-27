# What a replacement CC can do: the same floors, about a quarter cheaper to heat with the same or better comfort

The original DEVIlink / Danfoss Link CC does one job: it holds every room at its setpoint. It
doesn't know what electricity costs, how cold tomorrow will be, or that the car is about to
charge.

My replacement does. It uses the same floor thermostats and room sensors, and every 15 minutes it
decides when each room should be heated, so that the house stays comfortable for as little money
as possible. It has heated my house in Finland since early November 2026, and since the price
control was switched on it has cut the cost of the floor heating by **about a quarter**.

![The finished controller on the wall, showing the clock, the plan and the floor plan, with the antenna pointing up](images/on-the-wall.jpg)

*My controller with 7" touch screen, mounted flush on the wall where the original CC used to be, with the power adapter and
all the cables hidden behind it. (The screen is black in reality; it looks blue here because of the
camera angle.)*

![The touchscreen's home screen: clock, plan for the next 24 hours, and the floor plan with each room's temperature](images/touchscreen-home.png)

*The touchscreen's home screen. Rooms that are heating glow amber, blue is frost protection and
grey is off. The strip on the left is the plan for the next 24 hours: the bars show the price, and
the coloured ones are when the floors will heat.*

The parts cost about 100 € in all: see [what it's built from](#what-its-built-from).

This page shows what it does, and what I would tell anyone thinking of building something
similar. The full controller source code is **not** published here, but this repository has what you need to start
your own: [the protocol](devilink-protocol-specification.md),
[the radio](cc1101-zwave-phy.md) and a [reference implementation](reference-implementation/README.md).

## The idea: your floor is a battery

For some time I had thought about buying a battery for my solar inverter: store more of the solar
energy, top it up at night when the Nord Pool price is low, and use it in the morning and afternoon
when prices are at their highest. But most of my electricity goes to the floor heating, so I
concluded that it would be much, much cheaper to simply use the floor itself as a battery of sorts.

A heated concrete floor takes hours to warm up and hours to cool down. The Nord Pool price changes
every 15 minutes, and can differ several times over within a day. So heat the floor while
electricity is cheap, and coast through the expensive hours on the heat already in it.

You hardly notice. When I left a small room unheated for seven hours on a mild autumn day, its air
cooled by 0.4 °C.

## What it saves

| Period | Saved | |
|---|---|---|
| November 2026, from the 10th | 30 % | the real house |
| December 2026, so far | 18 % | the real house |
| **So far** | **24 %** | |
| January 2027 | 24 % | simulated |
| February 2027 | 22 % | simulated |
| March 2027 | 19 % | simulated |
| April 2027 | 33 % | simulated |

- **Compared with what?** The original CC's way of heating: the same house on the same days, with
  every room held at its setpoint whatever the price. The heat is what the floors really used. The
  original's cost has to be calculated, since nobody can live the same day twice, and the
  controller does that every night on what it has learned about the rooms.
- **The simulated months** use the weather and prices of past winters, at the price level the
  futures market expected for early 2027. With the prices as they really were, four past winters
  gave 18-29 % for January-April.
- **The months differ because the prices do.** The more they swing, the more there is to gain, and
  November had some extremely expensive days.
- **The money is in October-April.** From May to September the house needs very little heating,
  and Nord Pool prices in Finland are usually low in summer. The simulations still save about half
  of May's cost, but that is only about 5 % of the euros saved from January to May.
- **You need a spot-price contract.** All of this takes advantage of electricity contracts where every
  time slot has its own price, such as those that follow Nord Pool. There the price can be several
  times higher or lower within 12-48 hours. With a fixed price per kWh there is next to nothing to
  gain from moving the heat.

## A planner, not a timer

The planner looks up to 48 hours ahead and works out when each room should heat, and how much. It
weighs:

- **Nord Pool prices** in 15-minute slots, with your own tax, transfer fee and margin added
- **a price forecast** for the hours not yet published, and you choose how cautiously to trust it
- **the weather forecast**: temperature, wind and sun, so the floor eases off before the sun starts
  warming the room
- **the whole house together**: rooms share walls, doorways and a floor slab, so heat in one is
  partly heat in the next
- **limits for every room**: how far it may go under and over its setpoint, how warm the floor must
  be, and how warm it may get, which protects wooden floors

This is the third generation, called M7. The first simply ranked the hours by price and heated in
the cheapest ones; it ran the house a few days in November. The second planned ahead, but could only add
heat, never hold it back, so it never got past its trial. M7 does both, and has run the house
since 1 December. It is a real optimisation (a linear program per room), and it runs on the
ESP32-S3 on the wall. No server or cloud service decides how the house is heated.

## It learns your house

Nobody has to type in insulation values. Every night the controller studies its own log of the past
weeks and works out, for each room:

- how fast the floor warms, and how long it holds the heat
- how much the room loses to the cold and the wind
- how much it gains from the sun through its windows, and from the rooms next to it

A new model is taken into use only if it would have predicted the past two weeks better than the
old one. If a floor starts to warm noticeably slower or faster than its model says, you get an
alarm.

## You decide what comfort is worth

Most "smart" heating gives you an eco mode and hopes you like it. Here, comfort has a price: you
say how many cents an hour at 1 °C under the setpoint is worth to you (per kW of the room's
heating). A room coasts only when that saves more than the comfort is worth. It is one slider, from
"saves more" to "nearer the setpoint":

| Comfort price | Saved, January-April | Time and depth under the setpoint, against the original |
|---|---|---|
| 4 c (my current setting) | 22 % | 1.7 times simulated. 1.4 times in the real house in December |
| 7 c (my previous setting) | 19 % | about half |
| 10 c | 17 % | about a quarter |

*Four past winters simulated, at their real prices.*

Look at the last two rows: the house can be **cheaper to heat and more comfortable than with the
original** at the same time.

The rest is adjustable too, on the touchscreen or in a browser: how far ahead to plan, the comfort
band of the house or of a single room, floor limits, price terms, the main fuse and the solar
panels.

## It knows what else is going on in the house

- **Electric car.** It reads the charging power live and knows when the car is due to charge. The
  floors heat before and after, so the car gets the power it needs. The screen shows how full the
  battery is and when it will be ready.
- **Main fuse guard.** It watches the current on each phase of the smart meter. If the oven and the
  kettle join in while the floors are heating, the room that can best spare the heat waits.
- **Solar power.** Surplus solar power is priced at what you would get for selling it, so on a sunny
  day the floors soak it up. It even notices when the panels are covered in snow, and stops
  counting on them.
- **Heat pump.** You can see what it is doing and control it from the same screen, and the planner
  allows for its heat in the rooms it reaches.
- **Fireplace.** There is no sensor on it. The controller sees the room warm faster than its model
  can explain, and the fireplace starts to glow on the floor plan. The nightly learning leaves
  those hours out, so a cosy evening doesn't teach it the wrong lesson.

## Everything you used the original for, only nicer

| | Original CC (Mk II) | My replacement |
|---|---|---|
| **Finding a room** | through menus | the home screen is **the floor plan of the house**: every room shows its temperature and glows by how hard it is heating. Tap a room, turn the dial |
| **Time control** | weekly schedules in half-hour steps, per room | no schedules to maintain: set the temperature you want, and the planner finds the hours |
| **Heating ahead** | learns how early to start | learns every room, and heats ahead for price, cold and sun |
| **Heat off, frost protection** | in the room's menu | one tap beside the dial |
| **Away mode** | with a start and an end | the same, opened from the home screen |
| **Floor temperature** | a minimum | a minimum and a maximum |
| **Room sensors on the wall** | change the setpoint there | the same sensors, but quicker: the floor thermostat had its new order within 0.2 s, against 0.7-5 s |
| **Limits and button lock** | yes | yes |
| **Alarms** | low battery, silent device | the same, with the time it began, plus the check of the room models |
| **A room sensor goes silent** | "turns up the heat" | holds the floor at the temperature it had |
| **Phone and computer** | no (only later models, through a cloud) | its own web page, which also works as an app on a phone, at home or away |
| **Updates** | no (only later models) | over Wi-Fi, going back to the old version by itself if the new one fails |

![The web page: the plan for the next 24 hours, away mode, car, fireplace, heat pump and the first rooms](images/web-page.png)

*The same controls in a browser, on a day with very cheap electricity: the floors are heating at
0.3 c/kWh. (That is the Nord Pool price with VAT, before tax and transfer.)*

## It shows its work

- **The plan:** the coming day's prices, heat, temperatures and car charging in one chart, for the
  house or a single room, with a plain list of what is coming up, such as "Pre-heating through the
  night" and "Coasting through the evening peak".
- **Reports:** every night it works out what the day cost, what it would have cost with the original
  CC, and how comfort compared, by day, month and room. It also shows the days when the original
  would have been cheaper.

  ![The report for 9 December: price per 15 minutes, the heat used, and the heat the original CC would have used](images/report-day.png)

  *9 December 2026, the best day of the month so far. From morning to late afternoon electricity cost around 40 c/kWh, everything included. The original CC (grey line) would have used over half of the day's heat in those hours. Mine (white line) used about a sixth there, and over half in the cheap evening: 7.51 € instead of 12.67 €.*

- **Simulations:** the same planner code runs on a PC against a simulated house, through whole
  winters of past prices and weather in minutes, so a new idea can prove itself before it touches
  the real floors. As a check, I gave the simulator only the prices and weather of
  10 November - 22 December. It said 24.2 % saved; the controller's own reports said 24.5 %.

## The house is never left cold

Under all of this runs a plain PI control loop that does what the original CC does: hold the
setpoint. The clever part is a layer on top, and it steps aside when it lacks what it needs:

- No prices for the current hour, or no valid plan: every room runs at its setpoint.
- No fresh weather: it uses the last forecast, then normal temperatures for the month.
- No reliable model of a room yet: that room simply runs at its setpoint.
- No internet: the prices and forecasts already fetched are used until they run out.

The worst case for missing data is a house heated the way it always was.

## What it's built from

Most people build things like this on top of Home Assistant, running on a home server, a Raspberry Pi
or similar. I wanted something more standalone: an embedded solution that needs less maintenance, with
no operating system to upgrade and fewer dependencies. So I chose an ESP32-S3, with everything
contained in one physical device.

I also quite enjoy working within hardware constraints, and having to really plan and optimize
everything, from memory use, storage and CPU cycles to radio timing and DMA buffers. Programming an ESP32 is
technically embedded development, but it feels a lot like writing software for a PC in the mid-90s,
30 years ago.

It doesn't take expensive hardware. Mine is a 7" ESP32-S3 touchscreen from Waveshare with a CC1101
radio:

| Part | Cost, shipping included |
|---|---|
| Waveshare ESP32-S3-Touch-LCD-7, the 7" touchscreen board | about 56 € |
| In-wall power supply, 230 V to USB-C PD | 25 € |
| CC1101 radio module, 868 MHz | 6 € |
| 868 MHz antenna with a short SMA pigtail soldered to the cc1101 | 6.50 € |
| 3D-printed back cover in PLA | about 5 € to print yourself, or about 25 € from an online printing service |
| Small microSD card for the logs, a few gigabytes is enough | less than 5 € (I used a 32 GB one I had at hand) |
| Cables, 1 kΩ and 10 kΩ resistors | I already had them, likely less than 1 € |

All in all that is about **100-105 €** if you print the cover yourself.

The in-wall power supply was an easy 1:1 swap in my house: the original CC was fed by a similar
in-wall adapter, so the new one took its place, and my CC hangs in exactly the same spot as the old
one did. **The in-wall supply is mains wiring, so leave that part to an electrician.**

You don't need an in-wall supply, though. Any cheap USB power adapter of about 2 A with a USB-C cable
will also work, and costs less.

I did not design the back cover. It is the
[Waveshare ESP32-S3 7 inch wall mount](https://www.printables.com/model/1524435-waveshare-esp32-s3-7-inch-wall-mount)
by [jdbär](https://www.printables.com/@jdbar_475372) on Printables, a remix of
[a wall mount case by Sergey Morozov](https://www.printables.com/model/1030369-waveshare-esp32-s3-7inch-capacitive-touch-display),
shared under [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/). Thank you both!

![The back of the Waveshare board without its cover: the CC1101 module on the left with its wires and two resistors, and the antenna pigtail](images/inside.jpg)

*The insides: the Waveshare board with its microSD card, and the CC1101 (the small board on the left)
soldered up with 3-wire SPI. The gold connector at the bottom is for the antenna. I took the photo
before adding one more 10 kΩ resistor, for the
[asynchronous transmit mode](reference-implementation/README.md#transmit-method-asynchronous-is-recommended).*

![Close-up of the CC1101 module's solder pads, with three resistors and the wires to the board](images/cc1101-closeup.jpg)

*The CC1101 up close, with that extra resistor in place: the beige 10 kΩ one, between GDO0 and SI.
The two blue ones were there from the start: 1 kΩ from SO to SI, which lets the two share one data
line, and 10 kΩ from CSn to 3.3 V, which keeps the radio quiet until the firmware has started.*

![The controller in its white 3D-printed case, seen from the back, with the antenna attached and the USB cable coming out of the middle](images/case-back.jpg)

*In its 3D-printed case, seen from the back. The USB cable comes out through the hole in the middle,
the keyhole slot is for hanging it on the wall, and the antenna screws on from the outside.*

## Tips if you want to build something similar

1. **Build the plain controller first.** Make it boringly reliable, then add the clever layers.
2. **Listen before you act.** Mine first ran in silence beside the original CC, logging what it
   *would* have done. Every new planner has gone through the same shadow period.
3. **Log everything from day one.** Room models need weeks of data, preferably with some cold days.
4. **Start with a simple price rule.** Heating in the cheapest of the next 12 hours, and holding back
   in the dearest, saved about as much as the planner in my simulations. What the planner adds is
   comfort: less than half the time more than 0.2 °C under the setpoint.
5. **Measure against an honest baseline.** I first restarted the "original CC" calculation from the
   real rooms every midnight. That gave it my cheaply stored heat for free, and hid about a third of
   the saving.
6. **Let the smart meter measure your floors.** Switch one room at a time fully on and off at night,
   and the meter shows its power and its phase.
7. **Keep the original CC.** The floor thermostats stop heating if their controller goes silent, and
   no fallback in software helps if the board itself dies. Then you unplug it and plug the original
   back in.

## My gift to you: the boring stuff, already done

You don't have to start from zero like I did and spend a month reverse engineering and learning and replicating how the protocol and original controller really works. This repository contains a
[reference implementation](reference-implementation/README.md) that takes care of most of the boring
stuff for you: the radio, the protocol, finding your network key and your rooms just by listening, and
a plain controller that can take over from the original CC. It is free to use and build on, so you can
go straight to the fun part.

It is a cut-down version of my own controller and has so far only been tested on a PC, so treat the
first run on real hardware as a test.

Ready to start? Go back to the [README](README.md) for where to begin.

---

Copyright (c) 2026 Andreas Öhman. All rights reserved for the text and pictures on this page. The ideas are free: you are welcome to build your own controller with everything described here. To reuse the text or pictures, please ask. The code and the other documents in this repository have their own, open licenses.
