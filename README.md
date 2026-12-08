# OpenCreator WLED

Drives a WiFi WLED strip (any LED count, auto-detected) from the printer state.

- **Heating**: white → red gradient as the hotend approaches target (bed: white → orange)
- **Ready**: soft breathing colour at target
- **Printing**: bright glow follows the carriage (X or Y axis), optional tool colours / progress bar
- Paused, complete (rainbow), cancelled, cooldown (red → blue), error, idle (+ auto power-off)

Settings page: `http://opencreatorsoc.local:8790/` (also in the Mainsail menu as "OC WLED"). Every state has a Test button.

## Install
    oc-plugin install <repo-url>

## WLED setup
In WLED: **Config → Sync → Receive UDP realtime** must be enabled (port 21324). Then enter the strip's host/IP in the settings page and press Check.

Works on the SoC and in tunneled mode (uses the SBC's Moonraker). Data is kept in `/usr/data/opencreator/oc_wled_data`.
