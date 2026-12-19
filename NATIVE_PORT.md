> Build: see README.md (`make clean && make CROSS_COMPILE=...`, binary in `scripts/oc-wled`). The notes below about `build-mips.sh` / `bin/oc-wled-native` are historical.

# Native C backend

The runtime service is now implemented in C. `scripts/start.sh` launches only
`bin/oc-wled-native`; it does not start the Python daemon. The existing
`web/index.html` is unchanged.

The native service includes:

- The printer-state engine and all configured RGB effects/transitions.
- Hotend and bed heating gradients, ready/paused/complete/cancelled/cooldown/error states.
- Carriage tracking, X1/Y/X2 virtual segments, axis reversal, calibration offsets,
  tool colours, progress and test-motion simulation.
- Moonraker discovery/query, SoC and Tunneled host selection, and G-code script calls.
- Chamber LED save/off/restore around printing and movement.
- WLED `/json/info` and `/json/state`, DNRGB UDP streaming, LED count/offset/reverse,
  brightness and idle power-off.
- The HTTP API and the existing settings page on port 8790.
- Validated configuration loading/saving using the same defaults and field limits.

The original Python application files are retained as a reference. Python is not
needed to run the daemon. The existing Mainsail-menu, Klipper-macro and SBC
installation helpers are still Python install-time helpers; the installer skips
those optional integrations if Creator has no Python interpreter.

## Build on Ubuntu 20.04 for Creator 5

The build script uses the Ingenic toolchain path already used for the native
Commander build. It first runs the native test suite, then cross-compiles and
installs the binary into `bin/`.

```bash
cd ~/oc-wled/native
./build-mips.sh
file ../bin/oc-wled-native
```

If the toolchain is in a different location:

```bash
CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu- ./build-mips.sh
```

The plugin package must contain `bin/oc-wled-native` before `scripts/install.sh`
is run. The installer preserves `/usr/data/opencreator/oc_wled_data`, including
`config.json`, `state.json` and the saved chamber LED state.

## Native tests

`make test` covers the engine, config validation and serialization, Moonraker
HTTP/query parsing, WLED JSON requests, DNRGB packet splitting, and an end-to-end
mocked daemon run including chamber LED save/off/restore.

```bash
cd native
make test
```
