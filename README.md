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
