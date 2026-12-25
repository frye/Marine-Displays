Boating with the Baileys
Apr 2026

ESP32 customisable display using data directly from the boats NMEA2000 network. 
------------------------------

It features:
- 95 N2K data fields supported — engine, transmission, fluid levels, rudder, heading, rate of turn, attitude, battery/DC, boat speed, depth, distance log, GPS position, COG/SOG, XTE, waypoints, AIS, wind, environment/temp/pressure, trim tabs, system time
- Customisable background images,
- Custom icons, 
- Alerting through icon colours and built in buzzer
- Global or Per Screen buzzer
- WebUI driven
- Touch and non Touch options
- Number display with different display options, Single large display, Dual screen, Quad Screen
- Anchor watch display
- Tanks display: one column per tank (up to 6), picked by fluid type and instance, so two black water tanks each get their own column. Water tanks come first in blue, then fuel in yellow, then waste in green. Each tank has its own warning level (orange) and full or empty level (red). Tap a tank to see its last 24 hours.
- Custom per-screen display labels (override the default field description shown on screen)
- Dual Gauge, Guage with added number display (Wind instrument style)
- Graph display with the option for an additional data source & data retained while device is powered
- Navigation Display with heading & Dual data fields
- Position and Time display
- AIS Radar display, with ranges from 0.1 to 20 NM including 0.25 NM. Up to 150 vessels are tracked and the nearest 50 in range are drawn. Names on the plot are off by default; "Show vessel names" in the AIS screen settings names the nearest 10. A SOG report above 0.5 kn turns a vessel green and marks it UNDERWAY immediately. Speeds above 0.3 through 0.5 kn need two fresh reports for green; two reports at or below 0.2 kn turn it blue. Between thresholds it keeps its confirmed colour. Grey means motion is unconfirmed or SOG is unknown; orange means lost (no position for 6 minutes) and takes priority over motion colours. A vessel is removed after 10 minutes. "Hide stationary vessels" in the AIS screen settings (off by default) leaves blue vessels off the radar, including ones that have since gone orange, so moving boats stand out near a marina. Hidden vessels don't use any of the 50 places, and grey vessels are still shown. While it is on, HIDDEN under TGT counts the vessels in range that are left off. Tap the "i" button in the bottom-right corner, or tap a vessel, to open the vessel info box: the selected vessel is bracketed in yellow, ◀ ▶ step through vessels nearest first, and the card shows name, range, bearing, SOG, COG, CPA, TCPA and n/N. Names on the plot are hidden while the card is open. × closes it again.
- Dimming with night mode, display sleep options
- Unit conversions
- OTA updates
- NMEA 2000 over WiFi from a gateway — see below

### AIS zoom controls

On the AIS radar, the top-right `+` button zooms in to the next smaller radius;
`-` below it zooms out. They stop and dim at 0.1 and 20 NM. A range changed on
the display is saved when you leave the AIS screen (or five minutes after the
last press), not while you watch it, because saving to internal flash briefly
glitches the picture. The web settings show the same selection.

### Tanks screen

Choose "Tanks" as the display type and pick up to six tanks in the web settings.
Each tank is a fluid type and an instance number from PGN 127505. Tanks heard
on the network or remembered from storage are listed first. Only the tanks
you pick are shown, and the columns get narrower as you add more.

- Columns are grouped by fluid: water (and live well), then fuel (diesel,
  gasoline and oil), then gray and black water. The default colors are blue,
  yellow and green, respectively.
  Tanks of the same kind keep the order you picked them in.
- A small icon under each tank shows its fluid (drop, fuel pump, toilet, tap,
  oil can or fish). It uses the configured fluid color before the first
  reading, then follows the fill color once a reading arrives.
- At the warning level both turn orange by default with a HIGH or LOW badge.
  At the full or empty level both turn red by default with FULL or EMPTY.
  Change any of these five colors per Tanks screen in the web settings or in
  the on-display screen editor under Style.
  Dashed lines inside the tank mark both, white for the warning and red for
  full or empty by default.
- Blank levels use 65% warning and 85% full for gray and black water, and 40%
  warning and 20% empty for fuel and water.
  "Warn when" Auto follows the fluid type; Full or Low overrides it.
- Volume shows under each tank when the tank sends its capacity, or when you
  enter one in litres.
- After 30 seconds without a valid level, the last percentage and volume stay
  visible with a grey fill and a warning icon. A banner flags stale or missing
  data; tanks with no known reading show `--`. A valid level clears that tank's
  warning, even if the value hasn't changed.
- Saved readings survive a reboot and are marked stale until live data arrives.
  The first reading is saved promptly; changes to the displayed percentage or
  reported capacity are saved at most once per minute. Unchanged readings
  aren't written again, and a sudden power cut can lose an unsaved change.
- **Reset tank readings** on the display or **Reset all tank readings** in web
  settings clears saved readings and chart history across all screens. Tank settings stay
  intact, and sensors that are still sending data can fill the display again.
- Tap a tank for the detail view: the tank with its volume and a chart of the
  last 24 hours (one sample every 5 minutes, kept in memory until the display
  restarts). Tap again, or wait a minute, to go back.

The layout drafts are in [docs/tank-mockups.html](docs/tank-mockups.html).

### Anchor controls

Every on-screen button on the AIS and Anchor screens is the same 44-pixel round,
blue-bordered button as the AIS "i" button (shared/DisplayUi/src/display_button.h).
On Anchor Watch, Drop here/Weigh anchor is an arrow button and the alarm is a bell
button, each with a caption underneath. The nudge buttons are spaced apart for
touch; radius steps and limits, anchor placement, and alarm behavior are
unchanged. An armed alarm still turns red.
As on AIS, a repeat tap on the same button within 200 ms is treated as contact
bounce; taps on different buttons are never filtered.

### NMEA 2000 over WiFi

For firmware development without hardware, use the [browser simulator](../simulator/README.md). It runs this project's normal merged firmware image with virtual display/touch/SD hardware and TCP or UDP gateway input, without a CAN connection.

Instead of wiring the display to the CAN bus, it can take the same NMEA 2000 data from a WiFi gateway. In the display's web page go to **Network Setup → Data source**, choose **WiFi gateway (NMEA2000)** and enter:

- **Gateway format**: YD RAW (Yacht Devices YDWG-02 / YDEN-02), Actisense NGT binary, or SeaSmart `$PCDIN` (Digital Yacht, Chetco and others). Use whatever your gateway is set to send.
- **Connection**: TCP (the display connects to the gateway's IP address and port) or UDP (the gateway sends to the display on a port).
- **Gateway IP address and port**, as shown in the gateway's own settings.

The display and gateway must be on the same WiFi network (your boat's router, or the gateway's own hotspot), set at the top of the same page. One **Save & Reboot** saves both. The display only receives: it never sends anything to the gateway or onto the NMEA 2000 bus. The Network Setup page shows whether it's connected and how many messages it has received. If it shows "unreadable lines", the format setting doesn't match the gateway.

Please report what works (and what doesn't) with your gateway on the [GitHub issues page](https://github.com/Boatingwiththebaileys/Marine-Displays/issues).

### NMEA0183 over TCP/UDP

For plain sentences rather than NMEA2000 gateway frames, select **TCP client
(NMEA0183)** or **UDP listener (NMEA0183)** in **Network Setup**, then **Save &
Reboot**. This input replaces CAN/the NMEA2000 gateway while selected.

For a DataHub stream forwarded through a remote service, enter the TCP relay
hostname (for example `remote.rdsensing.com`) and your assigned remote port.
The display connects out; it does not create the tunnel. Keep using existing
display-field selections where the stream supplies equivalent readings.

See [supported sentences, AIS, XDR naming and limitations](../docs/nmea0183.md).
Keep the repository's `shared` directory alongside this project when building.

ESP32-S3 Square Display

The hardware used (Supports V3 & V4 boards):
ESP32-S3 4inch Display Development Board, 480×480, 32-Bit LX7 Dual-Core Processor, Up To 240MHz Frequency, Supports WiFi & Bluetooth, With Onboard Antenna, ESP32 With Display https://www.waveshare.com/esp32-s3-touch-lcd-4.htm

This folder contains files and documentation for building the ESP32-S3 based square display.

Contents:
- PlatformIO project sources (refer to root `src/`)
- [Printable V4 wall enclosure with an M12 backplate](wall-enclosure/README.md)

Build and upload instructions:
1. Install PlatformIO and required toolchains.
2. Open the project root and run `pio run` then `pio run --target upload`.

### AIS movement vectors

Moving AIS targets get a thin line from the bow along their reported course
over ground. The line ends where the boat would be after a fixed time at its
reported speed, so a faster boat has a longer line. Every target uses the same
time, and that time follows the range so lines stay readable when you zoom.
The current time is shown under the range, for example `VECT 2 min`.

| Range | 0.1 NM | 0.25 NM | 0.5 NM | 1 NM | 2 NM | 5 NM | 10 NM | 20 NM |
|---|---|---|---|---|---|---|---|---|
| Vector time | 15 s | 30 s | 1 min | 2 min | 3 min | 8 min | 15 min | 30 min |

A short crossbar marks the projected position. If the projection runs past
the outer ring, the line stops at the ring with a small open chevron instead,
meaning it continues beyond the plot. Lines are drawn behind all vessel
symbols and your own boat, never stretched to look longer, and omitted when
less than 3 pixels would show beyond the bow. Only the nearest 50 targets,
the ones drawn, get a vector.

Only confirmed moving targets with a valid COG and SOG get a vector. Lost,
stationary, unconfirmed and unknown-motion targets keep their symbols without
one. A vector assumes constant course and speed: it is not a predicted
manoeuvre, a collision warning or motion relative to your own boat. There are
no vector settings.

### Host checks

From the repository root, compile `tools\test_ais_range.cpp` with `ESP32-S3_Square_Display-NMEA\src` on the include path and run the resulting executable to check the AIS range settings and movement vector geometry. `tools\test_ais_select.cpp` is built the same way and checks the vessel info box selection, stepping, tap hit-testing and CPA/TCPA.

Build `tools\test_ais_targets.cpp` with `src\ais_targets.cpp` and the same include path to check motion confirmation, source freshness, target lifetimes and which vessels "Hide stationary vessels" leaves off. Motion evidence is per vessel, not per redraw. A reading between thresholds interrupts a pending transition; a single spike at or below 0.5 kn cannot turn a stationary boat green. Missing SOG clears confirmation. Recovery after loss or an NMEA0183 reconnect starts a new confirmation sequence; the override above 0.5 kn still applies immediately. Slow Class B targets may take about three minutes between reports, so low-speed confirmation is not immediate. Blue means low observed speed, not proof that the boat is docked. Reported SOG and CPA/TCPA are not filtered by the colour classifier.

Signal K polls retain history by vessel key and count only increasing speed timestamps, resetting confirmation when the speed source changes. Missing/invalid speed timestamps cannot confirm low-speed motion and produce a rate-limited diagnostic; the single-reading override above 0.5 kn still applies. Native AIS input rejects identical deliveries with the same valid UTC second within a minute. Without a usable source timestamp, native streams count decoded position messages; delayed replays cannot always be distinguished from fresh broadcasts. Internal target speeds remain in knots regardless of display units.

### Checking display refresh

Anchor Watch batches sensor-driven visual updates at most every 200 ms, and
unchanged maps and labels are left alone. Alarm checks and track sampling still
run before the repaint gate.

The AIS radar is built from LVGL objects (rings, targets and labels) rather than
a full-screen canvas, so a change only redraws the small area around what moved.
That keeps PSRAM traffic down while the panel is reading the framebuffer, which
was the cause of the brief sideways shift seen during full repaints. It still
redraws at most once a second for target reports.

The existing `ENABLE_RGB_DIAG` build flag enables serial `[DISPLAY]` reports
every five seconds. They show AIS/anchor map render counts and elapsed render
microseconds, flushed pixels/bytes, maximum flush/LVGL-handler duration, frame
completion gaps, and free/minimum/largest-block internal RAM plus free PSRAM.
Render counts/totals and flush traffic cover the reporting interval; flush and
frame-gap maxima cover the run. These are not CPU-utilization or DMA-underrun
measurements. The SDK scans one framebuffer; adding an LVGL draw buffer would
not make scanout double-buffered.

For comparison, record the same input before and after the change: stationary
AIS, target bursts, heading/position changes, and Anchor Watch with a populated
track. Check GPS loss/recovery, anchor controls, alarms and screen switching.
Watch each affected screen for ten minutes and compare position, compass and
wind too. Use an app-only update that preserves settings and SD assets.
The simulator can check UI behavior, but only the physical display can confirm
that the horizontal nudge/flicker is gone.

The repaint-policy host check is `tools\test_display_refresh.cpp`, with the same
include path as the AIS range check. It also covers the dirty-area merging in
`src\dirty_rects.h`, kept for canvas screens. Without a local compiler, `pip install ziglang` and
`python -m ziglang c++ -std=c++17 -IESP32-S3_Square_Display-NMEA\src tools\test_display_refresh.cpp`
works. SDK upgrades and panel timing changes are not part of this rendering change.

See the main project root for full source code and assets.

Use an SD card for your icons and images. Store icons and PNGs (ideally monochrome images) so you can recolor them in the UI. Convert larger background images to `.bin` files. There is a conversion script in the project to help with this.

The display is 480x480, so make your background images this size.

Use 70x70 for icons.

I used Figma to create my images.

Save them on the SD card in a folder called `/assets`.

On first boot, the display creates an SSID called ESP32-SquareDisplay with the password: 12345678 - Browse to 192.168.4.1 to configure your display. 

Here is a video of the device running the code and the different display options - DIY ESP32 Marine MFD – Square Multifunction Boat Display using SignalK Data https://youtu.be/FAPvdz6oN7A

A new video is on its way about how to setup and use this display on the NMEA2k network, but for now, just connect the CAN H/L connections on the back of the display to your network and the display should show your data. Make sure the device is powered from the same source as the N2K network, remember termination and also placement of the display is important. Do so at your own risk.

The Baileys



How to convert PNG backgrounds
------------------------------

This project uses raw RGB565 `.bin` background files on the SD card. The workflow we used is:

- Convert `*.png` to RGB565 `.bin` using `convert_png_to_rgb565.py` (or run `batch_convert.sh` which calls it for the assets).
- Copy the produced `.bin` files to the SD card `assets/` folder on the display.

Example (from project root):

```bash
# convert a single PNG to a .bin
python3 convert_png_to_rgb565.py assets/Rev_Counter.png assets/Rev_Counter.bin

# or run the batch helper (installs Pillow if needed)
./batch_convert.sh
```
