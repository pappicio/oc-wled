# OpenCreator WLED

<img src="https://repository-images.githubusercontent.com/1488953313/68d5a43e-d620-4942-9d71-8ccb3f9952b5" alt="OpenCreator WLED" width="700">

<img src="docs/web-page.png" alt="Settings page with the live preview of the strip" width="700">

> **Disclaimer**
>
> This plugin is provided "as is", without warranty of any kind, express or implied. Whoever installs or uses it does so entirely at
> their own risk and under their own full responsibility. To the maximum extent permitted by law, the author accepts no
> liability of any kind for any damage, loss or injury, direct or indirect, to the printer, to prints, to property, to data or
> to people, arising from installing it, using it or not being able to use it. By installing it you accept these terms.

> **Native build (0.5.0)**: the resident daemon is C (`src/`), about 2 MB of RAM instead of a Python process.
> Build it on the PC with the Ingenic toolchain, the binary lands in `scripts/oc-wled`:
> `make clean && make CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu-`
> Python is only used at install time (Mainsail menu and macros). `app/*.py` is an older reference implementation.

Controls a WiFi WLED LED strip (any LED count, automatically detected) using live printer data from Moonraker.

## Printer or SBC?

There is a version for the SBC too, [oc-tunneled-wled](https://github.com/pappicio/oc-tunneled-wled), in Python: nothing runs on the
printer. **Only one of the two is installed**, and this installer asks:

| Printer | With an SBC | Without |
|---|---|---|
| **512 MB** | asks: here or on the SBC | installs here |
| **256 MB** | goes on the SBC, after a yes | stops: not enough memory |

If you choose the SBC, it is installed there from here: without a password after `oc-plugin link`, else over SSH. If the SBC already has
it, this installer says so and stops. Updates never ask and never stop.

## Requirements

The plugin does not drive the LEDs directly: it sends the colours over WiFi to a **WLED controller**.

- **A microcontroller supported by WLED**, typically an **ESP32** (ESP32, ESP32-S2, ESP32-S3, ESP32-C3; for
  example an ESP32 DevKit, Wemos/Lolin D32, Lolin S2 Mini, ESP32-C3 Super Mini). ESP8266 boards (D1 Mini) also run
  WLED but are slower and have less memory; an ESP32 is recommended, especially for long strips.
- **WLED installed on it**: the easiest way is the web installer at [install.wled.me](https://install.wled.me)
  (Chrome or Edge, board connected over USB). WLED **0.14 or newer** is recommended: the **WLED** tab of the plugin
  uses its JSON configuration API.
- **An addressable LED strip** supported by WLED (WS2812B, SK6812, WS2815, ...). Recommended: a **2.7 mm wide** 5 V
  strip, which sticks straight inside the edge of the printer. See [Mounting the strip](#mounting-the-strip).
- **A separate power supply for the strip: 5 V, at least 3 A**; 5 to 6 A for about 240 LEDs. See [Wiring and power](#wiring-and-power).
- **WLED connected to the same network as the printer** (first WiFi setup from the WLED access point
  `WLED-AP`, or during the web install).
- The Creator 5 running OpenCreator, in SoC or tunneled mode.

Once WLED is on the network, everything else (IP, name, LED count, data pin, power-on light) can be set from the
**WLED** tab of the plugin, see *WLED setup* below.

## Mounting the strip

<img src="docs/strip-mounted.jpg" alt="LED strip inside the top edge of the Creator 5, on three sides" width="700">

Look for a **2.7 mm wide addressable strip, 5 V, WS2812B, 160 LEDs per metre** in the online shops. It is so narrow that
it sticks **directly inside the top edge of the printer body: no brackets, no printed parts**.

- It goes round **three sides in a "C"**, in one piece: the two sides along X and the one along Y. The fourth, where the
  tools are docked, stays free. About 1.5 m, 240 LEDs.
- Start from the end nearest to the ESP and follow the arrows on the strip.
- Clean the edge with isopropyl alcohol and let it dry before sticking. Do not fold the strip sharply at the corners:
  make a small curve.
- Before removing the backing, move the head and the tools by hand, with the printer off, to all the corners: nothing must
  touch the strip or its wires.
- Then set the LEDs of each side (X1, Y, X2) in the settings page, see *Virtual carriage segments*.

In the photo the red light is the carriage effect: on each side it follows the position of the head.

## Wiring and power

> **230 V can kill.** Unplug everything before touching the wires. If you are not used to working with mains voltage,
> use a closed 5 V adapter: there is no 230 V wire to connect.

![Wiring of power supply, ESP32 and LED strip](docs/wiring.svg)

### How many amperes

It depends on the kind of strip. The narrow **2.7 mm** ones (160 LEDs per metre) take about 12 W per metre with
everything white at 100 %, that is about 15 mA for each LED:

| LEDs, 2.7 mm strip | All white at 100 % | 5 V supply |
|---|---|---|
| up to 160 | 2.4 A | 3 A (minimum) |
| **about 240 (a "C" around the printer)** | 3.6 A | **5 to 6 A** |
| 320 | 4.8 A | 8 A |

The author runs about 240 LEDs with a **6 A** supply, without problems.

**Classic wide strips** (10 mm, 5050 LEDs) take up to 60 mA for each LED, four times as much: 100 LEDs all white are 6 A.
Look at the W/m written by the seller, and divide by 5 to get the amperes for each metre.

oc-wled switches off the automatic current limiter of WLED, so choose a supply with some margin. If the strip flickers,
turns reddish or WLED restarts, the supply is not enough: use a bigger one or lower the brightness.

12 V strips (WS2815...): 12 V supply for the strip, and a 12 V to 5 V converter for the ESP. Never 12 V on the ESP.

### Where to put the supply

- **Outside the printer (easier and safer)**: a closed 5 V adapter with its own plug. Only the 5 V cable goes to the
  printer.
- **Inside the printer**: a closed or metal case supply, only if you know how to work on 230 V. Insulated terminals with
  their cover, PE to the case of the supply and to the metal frame, cables fixed and away from moving and hot parts, room
  for air. Do not take the 5 V from the printer's own boards.

### Connections

| From | To |
|---|---|
| Supply +5V | fuse, then strip +5V and ESP `5V` / `VIN` pin |
| Supply GND | strip GND **and** ESP GND (common ground: without it the data does not work) |
| ESP data pin | 330 ohm resistor, then strip `DIN` |

- **Data pin**: the one set in the **WLED** tab of the plugin. Default of WLED: **GPIO16** on ESP32, S2 and S3,
  **GPIO2** on ESP32-C3 and ESP8266 (`D4` on a D1 Mini). Check that your board has that pin free.
- **USB**: unplug it when the supply is connected, on many boards the two 5 V are joined.
- **Capacitor**: 1000 uF, 10 V or more, between +5V and GND at the start of the strip. The stripe on it goes to GND.
- **Fuse** on +5V: above the current you use, but not above what the supply and the wires can carry.
- **Wires**: thick and short for +5V and GND (for example 0.75 mm2 up to 5 A, 1.5 mm2 up to 15 A); keep the data wire
  short. If the far end is dimmer or reddish,
  bring +5V and GND there too.
- **Level shifter** (3.3 V to 5 V, for example 74AHCT125): usually not needed with a short data wire. Add it if the strip
  stays dark or flickers in the tests.

### First start

1. With everything unplugged, check + and - with a multimeter: reversed, they burn strip and ESP.
2. Measure 5 V at the supply before connecting the strip.
3. Start with low brightness, then try the effects from the page. Supply, wires and connectors must stay just warm.

More: [WLED wiring guide](https://kno.wled.ge/advanced/wiring/). You do the wiring at your own risk: no responsibility is
taken for damage or injuries.

## Effects

- **Heating**: white → red gradient as the hotend approaches its target temperature (bed: white → orange).
  Only the mounted tool (active extruder) and the bed count. A heater is heating while it is below
  `target − tolerance` (5 °C by default, setting *Temperature tolerance*). Once the target is reached during a
  print, temperatures are no longer checked until the print is paused, ends or is cancelled, so small swings around
  the target never flash the strip; a target raised by more than the tolerance (staged print start) starts a new
  heating step. Outside prints, a heater that is ready goes back to heating only 5 °C further below.
- **Ready**: soft breathing colour when the printer reaches the target temperature.
- **Printing**: live carriage tracking with a bright moving highlight, configurable background and glow width.
- **Carriage progress**: carriage-based progress effect.
- **Custom effects**: layer based effects per state, see below.
- **Tool colours**: optional tool-specific background colours during printing.
- **Paused, complete, cancelled, cooldown, error and idle**: independent configurable effects.
- **Klipper not connected / Klipper connected**: an effect while Moonraker/Klipper is not answering (power-on, firmware
  restart), then a short "connected" effect (5 s by default) when Klipper becomes ready, then idle.
  Works in SoC and tunneled mode (the Moonraker host is re-checked on every poll).
- **Idle carriage tracking**: optionally keep following carriage movement outside prints, using the configured idle background colour and brightness.
- **Automatic power-off**: optional strip power management.

## Live carriage tracking

OpenCreator reads the live toolhead position from Moonraker and maps the physical X or Y coordinate to the corresponding LED position.

The carriage effect supports:

- **Axis selection**: choose whether the effect follows X or Y.
- **Maximum travel**: configure the coordinate range used to map the carriage position to the LED strip.
  - X default: **310 mm**
  - Y default: **260 mm**
- **Min/Max offset adjustment**: independently calibrate the position at both ends of each axis.
  - X Min Offset Adjust
  - X Max Offset Adjust
  - Y Min Offset Adjust
  - Y Max Offset Adjust
- **Background colour**: choose the colour displayed by LEDs outside the carriage highlight.
- **Primary and secondary colours**: configure the carriage highlight colours.
- **Glow width**: adjust the width of the illuminated area around the carriage.

The Min and Max offset values are expressed in millimetres. OpenCreator interpolates the correction across the configured axis travel, allowing independent calibration at both ends.

A zero offset means no position correction.

## Virtual carriage segments

Three virtual LED regions can be configured on one physical WLED segment:

- **X1**: follows the X axis.
- **Y**: follows the Y axis.
- **X2**: follows the X axis.

Each region has its own enable option, first LED index, LED count and direction setting. X1 and X2 share the X carriage position; Y uses the Y position.

Virtual regions are managed by OpenCreator. Do not create three separate physical WLED segments in WLED.

## Settings and testing

Settings page:

    http://<printer IP>:8790/

The page is also available from the Mainsail menu as **OC WLED**.

Each printer state has its own Test button.

When virtual segments are enabled, additional carriage simulations are available:

- **X**: tests X1 and X2.
- **Y**: tests the centre Y segment.
- **Diagonal**: tests X and Y together.

The simulations move back and forth so that segment positions, start indices and LED counts can be checked without physically moving the printer.

## Static carriage tests

Under the **Printing** card (with the 3 virtual segments enabled) there are static tests next to the moving
simulations. The simulated carriage stays where you click until you press **Stop test**, and it goes through
exactly the same maths as the real carriage: **max travel** and **Min/Max Offset Adjust** are applied.

- **X1 + X2 · same side**: Start / Centre / End of the X travel, X1 and X2 on the same physical side.
- **X1 + X2 · inverted**: X1 at the chosen position, X2 on the opposite side (X1 right → X2 left).
- **Y**: Start / Centre / End of the Y travel.

Start = 0 mm, Centre = half of the max travel, End = max travel. Below the buttons the page shows the simulated
position in mm, the calibrated position and which LED is lit in each segment (`LED 12/22 (#12)` = index inside
the segment / segment size / index on the strip), so you can compare it with the real carriage placed at the same point.

## Custom effects

Every state card has an **Custom effect** selector (`Default` keeps the old behaviour). Effects are interchangeable:
any effect can be used for any state. The **Effects editor** tab creates, edits, tests, imports and exports them.

- Built-in effects ship in `effects/builtin/` (read only). Your own live in `oc_wled_data/effects/` (`u:<name>`).
- The editor lists them in three groups, chosen by the `position` field: **Builtin** and **WLED** side by side,
  **Custom** below. Anything saved or imported by a user is always `custom`, whatever the file says.
- **Test on the strip** plays the effect on the real LEDs without saving it; **Use for state** assigns it.
- Export / import is a plain `.json` file, so effects can be shared (a forum post, a GitHub folder, ...).
- Effects are data only: nothing is executed. The daemon validates and clamps everything (max 8 layers, 16 KB).

### Format (`oc-wled-effect/1`)

```json
{
  "format": "oc-wled-effect/1",
  "name": "Chase mirrored",
  "author": "you",
  "position": "custom",
  "description": "optional",
  "duration_s": 4,
  "layers": [
    { "type": "solid", "target": "all", "color": "#200000", "brightness": 40 },
    { "type": "chase", "target": "x1+x2", "link": "mirror", "colors": ["#ff3b30", "#ffa000"],
      "speed": 0.5, "width": 6, "bounce": true },
    { "type": "breathe", "target": "y", "color": "#ff3b30", "period_s": 2, "floor": 20 }
  ]
}
```

Layers are painted bottom to top. Common fields: `type`, `target` (`all`, `x1`, `y`, `x2`, `x1+x2`), `blend`
(`replace`, `add`, `multiply`), `opacity` and `brightness` (0-100), `reverse`, `drive` (`time` or `progress`).

| type | uses |
| --- | --- |
| `solid` | `color` |
| `gradient` | `colors` (1-6), `scale` (repeats), `speed` (scroll) |
| `rainbow` | `scale`, `speed` |
| `breathe` | `color`, `period_s`, `floor` (%) |
| `flash` | `color`, `hz`, `duty` (%) |
| `chase` | `colors` (head to tail), `speed`, `width`, `count` (heads), `bounce` |
| `sparkle` | `colors`, `density` (%), `speed` |
| `fill` | `colors` (thermometer, follows the progress) |
| `carriage` | `color`, `width`, `axis` (`x` or `y`); follows the real carriage with all calibrations |
| `fire` | `colors` (cold to hot), `speed`, `density` (sparks) |
| `meteor` | `colors`, `speed`, `width` (tail), `bounce` |
| `scanner` | `colors`, `speed`, `width` (tail), `count` (1 or 2 eyes) |
| `twinkle` | `colors`, `density`, `speed` |
| `candle` | `color`, `speed`, `floor` |
| `heartbeat` | `color`, `period_s`, `floor` |
| `lightning` | `color`, `density` |
| `waves` | `colors`, `scale` (waves), `speed` |
| `plasma` | `colors`, `scale`, `speed` |
| `police` | `colors` (2), `hz` |
| `theater` | `colors`, `count` (gap), `speed` |
| `wled` | `fx` (WLED-style effect, see below), `sx` speed and `ix` intensity (0-255), `colors` (palette, 1-6) |

`position` (`builtin`, `wled`, `custom`) only decides the list the effect appears in.

### WLED-style effects (`type: "wled"`)

32 effects in the style of the classic WLED 1D effects, also available ready-made in the **WLED** list:
`wipe`, `wipe_random`, `sweep`, `fade`, `scan`, `dual_scan`, `blink`, `running`, `colorloop`, `rainbow_cycle`,
`colorwaves`, `pride`, `palette_flow`, `sparkle`, `sparkle_dark`, `glitter`, `twinklefox`, `dissolve`, `fireworks`,
`popcorn`, `ripple`, `comet`, `sinelon`, `juggle`, `bpm`, `bouncing_balls`, `fire_flicker`, `lake`, `pacifica`,
`strobe`, `multi_strobe`, `strobe_rainbow`.

Like in WLED they use a speed (`sx`) and an intensity (`ix`) from 0 to 255; the layer colours are the palette.
Every effect works in proportion to the length it draws on, so it looks the same on the whole strip or on X1 / Y / X2,
with 234 LEDs or with 64.

- `drive: "progress"` follows the progress of the state (heating, printing, cooldown). In the other states the layer
  loops on `duration_s` instead, so the same effect works everywhere.
- `target: x1 / y / x2 / x1+x2` needs **Use 3 virtual segments**; without it the layer covers the whole strip.
- `link` (for X2 and X1+X2): `same` = X1 and X2 move together on the carriage (X2 is wired the other way round),
  `mirror` = opposite physical directions.
- API: `GET /api/effects`, `POST /api/effects/get|save|delete`, and `POST /api/test` accepts `{"state": ..., "custom": {...}}`.

## Enable or disable effects

Every state has an **Effect enabled** checkbox.

When disabled, the effect is greyed out and the strip can either remain off (**Strip off**) or display a fixed colour at the selected brightness.

## Activity log

**Advanced → Activity log** chooses how much the daemon writes to its log (in `/tmp`, collected by oc-plugin). It applies as soon as the settings are saved.

| Level | What is written |
| --- | --- |
| Off (default) | Startup, WLED connected/unreachable, errors: same as before |
| Activity | Plus every effect change with the reason (Moonraker, klippy, print state), WLED on/off, tests |
| Debug | Plus Moonraker/klippy changes, Klipper hysteresis, heating latch and cooldown, frames that go dark or bright at once, frames not sent |
| Verbose | Plus one line per Moonraker poll (temperatures, targets, progress): big log, use it only for a short time |

Lines get a timestamp (to the tenth of a second) when the log is not off. To read it on the printer:

```
grep 'OpenCreator WLED' /tmp/*wled*.log | tail -40
```

## Power and brightness

The settings page provides a power button and a master brightness slider.

Available Mainsail macros (in `config/api-server/oc-wled.cfg`, on the SBC in `config/mode-monitor/oc-wled.cfg`):

    WLED_ON
    WLED_OFF
    WLED_TOGGLE
    WLED_BRIGHTNESS BRIGHTNESS=1..100

Manual power-off survives restarts and keeps the strip off until it is manually switched on again.

## The touchscreen page

With [HappyScreen](https://opencreatorcfw.github.io/happyscreen/) 0.8.0 or newer and an up to date OpenCreator the touchscreen has a
**WLED** page: strip on and off, brightness, what it is showing, and a button for each action and effect that you tick with
**HappyScreen** in the settings page (up to 40, saved at once). A tap plays it for 10 seconds, or until a print starts with
**Keep it on**; another tap stops it. It is in **Settings**, **HappyPlugins**; for a tile on the home screen hold a widget there and
add **WLED**.

**Add to HappyScreen**, under the tabs of the settings page, puts the page on the touchscreen or takes it away; the ticks stay. The
API Server (1.24.10 or newer) does it. The switch and the ticks are kept on the printer in `bridge/data/oc-wled-screen`, so they are the same for this plugin and for oc-tunneled-wled. The page
talks with this plugin through Moonraker, never through Klipper: it can be used during a print.

## The printer's own light

With a WLED strip the light of the printer is not needed, so the installer turns it **off at start**, on the
Creator and on the SBC (tunneled). It writes this with its macros in `oc-wled.cfg`, in the folder that the API Server
(`config/api-server/`) or the Mode Monitor of the SBC (`config/mode-monitor/`) loads after `printer.base.cfg`, so it wins:

    [led chamber_led]
    white_pin: PB5
    hardware_pwm: False
    initial_WHITE: 0.0

- **If `[led chamber_led]` is already in your `my-printer.cfg` or `printer.cfg`, it is not touched and nothing is added.** The
  same for the `WLED_...` macros.
- You want it on or dim? Change `initial_WHITE` (0.0 to 1.0) there: updates keep your value.
- For one time only: `SET_LED LED=chamber_led WHITE=1`. The light can still be turned on from the screen.
- Until 0.6.1 all this was in `my-printer.cfg`: the update moves it, after a backup, and keeps your `initial_WHITE`. With an API
  Server before 1.29.0 or a Mode Monitor before 2.13.0 it still goes there: `my-printer.cfg` is created if missing, and `[include my-printer.cfg]` is added to `printer.cfg` after the other
  includes and before the `#*#` block. Before every change a `.bak.oc-wled-<date>` copy is made.
- The SBC is changed through its Moonraker, also in SoC mode: no password. Only if that Moonraker does not trust
  the Creator, the installer asks for SSH.
- Klipper is restarted only if something changed and no print is running.
- Removing the plugin takes everything away, on both.

## Installation

    oc-plugin install <repo-url>

## WLED setup

Connect WLED to your WiFi once (WLED access point or install.wled.me), then everything else is done from the
**WLED** tab of the settings page:

- **Search** finds the WLED devices on the printer's network; **Use this** picks one.
- **WLED configuration**: DHCP or static IP / gateway / subnet, network name (default `opencreatorled`, i.e.
  `opencreatorled.local`), LED count, data pin, and the power-on light (effect, colour, brightness) stored
  **inside WLED** as boot preset 250, so the strip lights up by itself before the plugin connects.
- On every apply the WLED **automatic brightness limiter is switched off** and the **global brightness factor is
  set to 100 %**: brightness is handled by oc-wled (make sure your power supply can feed the strip).
- **Apply and reboot WLED** writes everything and reboots WLED once; the page waits for WLED on its new address
  and the plugin follows it.
- **Test effect (10 s)** shows the WLED effect on the real strip and, in the preview, the colours read back from
  WLED (WLED "Peek" websocket, `/json/live` as fallback). Everything else is disabled until the test ends.

The plugin always talks to WLED by IP: a name such as `opencreatorled.local` is resolved once and looked up again
only if WLED stops answering (for example a new DHCP address). Every change reads WLED's `/json/cfg`, changes only
the plugin's fields and sends the whole object back, so pin, LED type and the rest of the WLED setup are kept.

Manual setup in WLED, if you prefer:

1. Configure one physical segment covering the entire LED strip.
2. Enable **Config → Sync → Receive UDP realtime**.
3. Use UDP realtime port **21324**.
4. Enter the WLED device hostname or IP address in the OC WLED settings page.
5. Press **Check** to verify the connection.

OpenCreator sends LED data using the WLED UDP realtime protocol. The physical WLED segment must cover the complete strip; X1, Y and X2 are virtual regions managed by OpenCreator.

## Compatibility and data

Works in both SoC and tunneled mode, using the appropriate Moonraker connection.

Configuration and runtime data are stored in:

    /usr/data/opencreator/oc_wled_data

## Trying it on a PC (simulator)

The daemon is plain C, so it also runs on a Linux PC or VM, with the simulated C-shaped strip in the browser,
even without WLED (the LED count then comes from the end of the farthest enabled segment):

    make clean && make CROSS_COMPILE= CFLAGS="-Os -Wall -pthread" STATIC=0
    mkdir -p /tmp/ocsim
    echo '{"moonraker_url":"http://PRINTER-IP:7125"}' > /tmp/ocsim/config.json
    OC_PLUGIN_ROOT=$PWD ./scripts/oc-wled --data-dir /tmp/ocsim --port 8790 --bind 0.0.0.0

Open `http://VM-IP:8790` (with VirtualBox NAT add a port forward 8790 → 8790 and open `http://127.0.0.1:8790`).
Rebuild for the printer afterwards with `make clean` and the Ingenic `CROSS_COMPILE`.

Without that toolchain, Zig builds the same kind of binary (`pip install ziglang==0.17.1`):

```sh
python3 -m ziglang cc -target mipsel-linux-musleabihf -mcpu=mips32r2+nan2008+fp64 -Os -std=gnu99 -static -s \
  -Wl,--gc-sections -Wl,-z,stack-size=8388608 -ffunction-sections -fdata-sections -pthread \
  -o scripts/oc-wled src/wled.c src/json.c src/util.c -lm
```

## Credits and legal notice

The effects in the **WLED** list (`"position": "wled"`) are inspired by the effects of the
[WLED](https://github.com/wled/WLED) project by Christian Schwinne and the WLED contributors. They were
**written from scratch** for OpenCreator WLED: they contain no WLED code, only the names and the general look of
the effects are taken. WLED is released under the [EUPL-1.2](https://github.com/wled/WLED/blob/main/LICENSE).

Some effects (Fire, Pacifica, Twinklefox) also recall animations made popular by the examples of the
[FastLED](https://github.com/FastLED/FastLED) library.

OpenCreator WLED is **not affiliated with or endorsed by** the WLED or FastLED projects. "WLED" is used only to
describe compatibility and where the ideas come from.

## Variabile klipper
`/api/status` espone `klipper`: `null` all'avvio (Klipper mai connesso), `1` connesso, `0` connesso prima e poi perso.
Finche non e `1` la strip mostra solo l'effetto "Klipper in attesa" (nessun altro stato, overlay o copia di uno stato precedente).
Le micro-cadute restano assorbite dall'isteresi (`lost_s`, `stable_s`). Il log activity riporta `klipper null/1/0` a ogni cambio stato.

## What it installs or checks

The OpenCreator plugins work together, so installing or updating any of them checks that these are present on both
machines, and installs the missing ones:

| Machine | Plugin | What it is for |
|---|---|---|
| Creator 5 (SoC) | [api-server](https://github.com/pappicio/api-server) | dashboard of the Creator, SoC / tunneled switch, sync with the SBC |
| SBC | [oc-plugin manager for SBC](https://github.com/pappicio/oc-plugin-manager-for-SBC-) | `oc-plugin` on the SBC: installs and starts its plugins |
| SBC | [oc-tunneled-mode-monitor](https://github.com/pappicio/oc-tunneled-mode-monitor) | dashboard of the SBC, SoC / tunneled switch, sync with the Creator |

The two machines find each other with OpenCreator's own link ([oc-plugin link](https://opencreatorcfw.github.io/cfw/rpi-klipper/link/)): mDNS is not needed any more. The plugins opencreator-mdns and oc-tunneled-mdns are removed when all the plugins on both machines are up to date.

For itself, this plugin also installs or checks:

- macros and LED settings in a file of its own, `oc-wled.cfg`, on the Creator and on the SBC (there through Moonraker, SSH only if Moonraker refuses)
- the Mainsail menu entry
- the WLED page of HappyScreen

- **At install** it asks if an SBC is connected. If yes, it asks IP address (suggested when the two are linked), user `[pi]`,
  SSH port `[22]` and password. Without an SBC, only the Creator side is installed.
- What is already there is updated only when its repository has a newer version; its settings stay. The password goes to `ssh` only and is not stored.
- **An update** asks for the other machine only if something is missing there or too old.
- If the other machine is off or the password is wrong, this plugin is installed all the same.
- During a print nothing of this is installed. To run the check later, from the plugin folder: `sh scripts/oc-peer.sh`
- **Uninstalling** removes only this plugin, never the ones in the table.
