# OpenCreator WLED

> **Native build (0.4.0)**: the resident daemon is now C (`src/`), about 2 MB of RAM instead of a Python process.
> Build it on the PC with the Ingenic toolchain, the binary lands in `scripts/oc-wled`:
> `make CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu-`
> Python is only used at install time (Mainsail menu and macros). `app/*.py` is the reference implementation (used by `tests/`).

Controls a WiFi WLED LED strip (any LED count, automatically detected) using live printer data from Moonraker.

## Effects

- **Heating**: white → red gradient as the hotend approaches its target temperature (bed: white → orange).
- **Ready**: soft breathing colour when the printer reaches the target temperature.
- **Printing**: live carriage tracking with a bright moving highlight, configurable background and glow width.
- **Carriage progress**: carriage-based progress effect.
- **Custom effects**: layer based effects per state, see below.
- **Tool colours**: optional tool-specific background colours during printing.
- **Paused, complete, cancelled, cooldown, error and idle**: independent configurable effects.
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

    http://opencreatorsoc.local:8790/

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
- **Test on the strip** plays the effect on the real LEDs without saving it; **Use for state** assigns it.
- Export / import is a plain `.json` file, so effects can be shared (a forum post, a GitHub folder, ...).
- Effects are data only: nothing is executed. The daemon validates and clamps everything (max 8 layers, 16 KB).

### Format (`oc-wled-effect/1`)

```json
{
  "format": "oc-wled-effect/1",
  "name": "Chase mirrored",
  "author": "you",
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

- `drive: "progress"` follows the progress of the state (heating, printing, cooldown). In the other states the layer
  loops on `duration_s` instead, so the same effect works everywhere.
- `target: x1 / y / x2 / x1+x2` needs **Use 3 virtual segments**; without it the layer covers the whole strip.
- `link` (for X2 and X1+X2): `same` = X1 and X2 move together on the carriage (X2 is wired the other way round),
  `mirror` = opposite physical directions.
- API: `GET /api/effects`, `POST /api/effects/get|save|delete`, and `POST /api/test` accepts `{"state": ..., "custom": {...}}`.

## Enable or disable effects

Every state has an **Effect enabled** checkbox.

When disabled, the effect is greyed out and the strip can either remain off (**Strip off**) or display a fixed colour at the selected brightness.

## Power and brightness

The settings page provides a power button and a master brightness slider.

Available Mainsail macros (added to `my-printer.cfg`, also on the SBC in tunneled mode):

    WLED_ON
    WLED_OFF
    WLED_TOGGLE
    WLED_BRIGHTNESS BRIGHTNESS=1..100

Manual power-off survives restarts and keeps the strip off until it is manually switched on again.

## Installation

    oc-plugin install <repo-url>

## WLED setup

In WLED:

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
