Boating with the Baileys
Feb 2026

ESP32 customisable display using data from SignalK. 
------------------------------

### NMEA0183 over TCP/UDP

In **Network Setup**, select **TCP client (NMEA0183)** or **UDP listener
(NMEA0183)** instead of Signal K, enter the endpoint/listening port, and choose
**Save & Reboot**. TCP accepts a reachable hostname such as
`remote.rdsensing.com` and your assigned relay port for a forwarded DataHub
stream. No Signal K server is needed in this mode.

See the [shared sentence/path and XDR reference](../docs/nmea0183.md) for
supported readings, AIS, source selection, and limitations. Keep the repository's
`shared` directory alongside this project when building.

It features:
- Customisable background images,
- Custom icons, 
- Alerting through icon colours and built in buzzer
- Global or Per Screen buzzer
- WebUI driven
- Touch and non Touch options
- Number display with different display options, Single large display, Dual screen, Quad Screen
- Guage with added number display (Wind instrument style)
- Graph display with the option for an additional data source & data retained while device is powered
- Navigation Display with heading & Dual data feilds
- Position and Time display
- AIS Radar display. Vessel names on the plot are off by default; "Show vessel names" in the AIS screen settings names the nearest 10.

### Anchor controls

Every on-screen button on the AIS and Anchor screens is the same 44-pixel round,
blue-bordered button as the AIS "i" button (shared/DisplayUi/src/display_button.h).
On Anchor Watch, Drop here/Weigh anchor is an arrow button and the alarm is a bell
button, each with a caption underneath. The nudge buttons are spaced apart for
touch; radius steps and limits, anchor placement, and alarm behavior are
unchanged. An armed alarm still turns red.
As on AIS, a repeat tap on the same button within 200 ms is treated as contact
bounce; taps on different buttons are never filtered.

ESP32-S3 Square Display

The hardware used (Supports V3 & V4 boards):
ESP32-S3 4inch Display Development Board, 480×480, 32-Bit LX7 Dual-Core Processor, Up To 240MHz Frequency, Supports WiFi & Bluetooth, With Onboard Antenna, ESP32 With Display https://www.waveshare.com/esp32-s3-touch-lcd-4.htm

This folder contains files and documentation for building the ESP32-S3 based square display.

Contents:
- PlatformIO project sources (refer to root `src/`)

Build and upload instructions:
1. Install PlatformIO and required toolchains.
2. Open the project root and run `pio run` then `pio run --target upload`.

See the main project root for full source code and assets.

Use an SD card for your icons and images. Store icons and PNGs (ideally monochrome images) so you can recolor them in the UI. Convert larger background images to `.bin` files. There is a conversion script in the project to help with this.

The display is 480x480, so make your background images this size.

Use 70x70 for icons.

I used Figma to create my images.

Save them on the SD card in a folder called `/assets`.

On first boot, the display creates an SSID called ESP32-SquareDisplay with the password: 12345678 - Browse to 192.168.4.1 to configure your display. 

Here is a video of the device running the code and the different display options - DIY ESP32 Marine MFD – Square Multifunction Boat Display using SignalK Data https://youtu.be/FAPvdz6oN7A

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
