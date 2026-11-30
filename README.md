# Plane Radar — ESP-IDF edition

ESP-IDF port (no PlatformIO, no Arduino component) of
[MatixYo/ESP32-Plane-Radar](https://github.com/MatixYo/ESP32-Plane-Radar), MIT license,
with an extra nearest-aircraft view.

Hardware: ESP32-C3 Super Mini + 1.28" round GC9A01 display (240×240, SPI).
3D-printed case: see the original repository.

## Wiring

| Display | ESP32-C3 |
|---------|----------|
| VCC | 3V3 |
| GND | GND |
| RST | GPIO 0 |
| CS | GPIO 1 |
| DC | GPIO 10 |
| SDA (MOSI) | GPIO 3 |
| SCL | GPIO 4 |

## BOOT button (GPIO 9)

| Action | Effect |
|--------|--------|
| Single tap | Next range preset (5 / 10 / 15 / 25 km) |
| Double tap | Switch between radar and nearest-aircraft view (saved) |
| Hold 3 s | Clear Wi-Fi, location and units, reboot into setup |

## Views

- **Radar**: as in the original project.
- **Nearest aircraft**: callsign, airline, destination city (or origin city for flights
  landing at a home airport), route codes, type, altitude, speed, distance, and an arrow
  on the rim pointing at the aircraft. Routes come from [adsbdb](https://www.adsbdb.com/)
  and can be missing or wrong. Home airports are set in `menuconfig` > Plane Radar
  screens (Paris airports by default).

## Build and flash

Requires ESP-IDF 5.3 or later. Dependencies (LVGL, the GC9A01 driver, mDNS) come from
the ESP-IDF component registry on the first build.

    make build              # release firmware in build/release
    make flash-monitor      # build, flash, open the logs
    make menuconfig         # release settings

Override the port with `make flash PORT=/dev/ttyUSB1`.

Each variant keeps its own `sdkconfig` in its build folder, generated from
`sdkconfig.defaults`. After editing `sdkconfig.defaults`, run `make clean`.

## Debug build

Adds a memory report to the logs every 30 s (free heap, lowest free heap, largest
free block, and the remaining stack of the app tasks):

    make flash-monitor-debug   # debug firmware in build/debug

`sdkconfig.debug` turns on `CONFIG_PLANE_RADAR_DEBUG` on top of the defaults. The
release build leaves this code out entirely.

## First boot

1. Join the `PlaneRadar-Setup` Wi-Fi network.
2. The setup page usually opens by itself. Otherwise open `http://192.168.4.1`
   (or `http://plane-radar.local`).
3. Enter your 2.4 GHz network, and your **latitude and longitude** (Amsterdam by
   default, see `menuconfig` > Plane Radar defaults).

The setup network is a captive portal: while it is up, a small DNS server
answers every name with the device's address and unknown pages redirect to the
setup page. Phones check for internet access right after joining a network, so
they land on the page and show "Sign in to network". It is a convenience only:
typing the address works too.

Once connected to your network, the access point and the DNS server stop. The
same page stays available at `http://plane-radar.local` or the device's IP.

## Differences from the original

| Original (Arduino) | This port |
|---|---|
| WiFiManager | `net` (Wi-Fi state machine) and `portal` (page, captive DNS) components |
| HTTPClient + hand-written chunked decoder | `esp_http_client` |
| ArduinoJson | LwJSON stream parser (vendored in `components/lwjson`) |
| TLS without verification (`setInsecure`) | certificate verified (ESP-IDF bundle) |
| Preferences | `settings` component (NVS) |
| ESPmDNS | `espressif/mdns` component |
| Display library | `esp_lcd` GC9A01 driver and LVGL 9 |
| `setup()` / `loop()` | `app_main()` starts the components; each runs on its own task or timers, driven by events |

- The web page is simpler than WiFiManager's (no info or update pages).
- From the local network, if a new Wi-Fi network fails, the previous one is restored.
- Settings from an installed PlatformIO firmware must be entered again.
- As in the original, the settings page has no password and the setup access point is open.

## Code layout

Plain C, one ESP-IDF component per concern (`components/`):

| Component | Role |
|---|---|
| `settings` | user settings in NVS, `SETTINGS_EVENT` on change |
| `button` | BOOT button gestures, `BUTTON_EVENT` |
| `net` | Wi-Fi state machine, `NET_EVENT` |
| `portal` | settings page and captive DNS |
| `flights` | aircraft (adsb.fi) and routes (adsbdb), fetch task |
| `display` | SPI panel and LVGL setup |
| `ui` | UI task and screens |
| `lwjson` | vendored JSON stream parser |

Generated sources: `scripts/build_large_airports.py` (runway data, OurAirports) and
`scripts/build_fonts.py` (Noto Sans Bold, SIL OFL, needs `pip install freetype-py`).
