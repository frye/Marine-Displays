# Marine display simulator

Runs the **normal ESP32-S3-Touch-LCD-4 NMEA firmware** in a browser, including the Copilot browser canvas. This is ESP32 instruction emulation, not a rewritten dashboard. Display pixels come from the firmware's RGB DMA buffers; pointer input goes through a virtual GT911.

The local Python process bridges TCP and unsolicited UDP to the emulated WiFi network. There is no CAN adapter or physical bus connection. For the round knob board, use the [stock firmware profile](#18-inch-knob-stock-firmware).

## Start on Windows

Use Python 3.11 or newer and the repository's normal PlatformIO toolchain. From the repository root in PowerShell:

```powershell
python -m venv .\simulator\.venv
.\simulator\.venv\Scripts\python.exe -m pip install -r .\simulator\requirements.txt
.\simulator\.venv\Scripts\python.exe .\simulator\prepare.py
python -m platformio run --project-dir .\ESP32-S3_Square_Display-NMEA --environment waveshare_square
python .\tools\merge_firmware.py .\ESP32-S3_Square_Display-NMEA waveshare_square .\simulator\.state\firmware.bin
.\simulator\.venv\Scripts\python.exe .\simulator\server.py --firmware .\simulator\.state\firmware.bin
```

Open **http://127.0.0.1:18745/** in the Copilot browser canvas or a Chromium browser. Keep the server running; Ctrl+C stops it. Later starts can omit `--firmware` to resume saved flash and SD state.

`prepare.py` downloads ESP-EMU 1.3.0 and verifies its pinned SHA-256 before extracting the runtime into the ignored `.runtime` folder. Firmware is never uploaded to Espressif or another service.

## 1.8-inch knob stock firmware

The Waveshare **ESP32-S3-Knob-Touch-LCD-1.8** uses the same local ESP-EMU runtime and browser controls as the square simulator. The knob profile boots the unmodified stock S3 image, renders the firmware's 360×360 QSPI output, and sends pointer and knob input through the CST816 I2C registers and the encoder GPIOs.

1. Follow the first three commands in [Start on Windows](#start-on-windows) to prepare the Python environment and runtime. No PlatformIO build is needed.
2. Download the [official Waveshare stock ZIP](https://files.waveshare.com/wiki/ESP32-S3-Knob-Touch-LCD-1.8/ESP32-S3-Knob-Touch-LCD-1.8-BIN.zip) outside this repository. Leave it zipped.
3. Run this from the repository root, substituting the path to your ZIP:

   ```powershell
   .\simulator\.venv\Scripts\python.exe .\simulator\server.py --knob-stock "$HOME\Downloads\ESP32-S3-Knob-Touch-LCD-1.8-BIN.zip"
   ```

Open **http://127.0.0.1:18747/**. Tap or drag on the circular display. Use the two **Turn** buttons for one detent each. The stock clock's timer reacts to knob turns; in that view, tap **1m** or **1h** to choose the increment. First boot can take several seconds. The stock ZIP is read locally, not extracted or modified. Reloading discards in-memory flash changes and the blank virtual SD card. This profile starts no NMEA or HTTP bridge and can run alongside the square profile; `--port` changes its UI port.

The second ESP32, Bluetooth, audio, physical haptics, and backlight timing are out of scope. See the [Waveshare wiki](https://www.waveshare.com/wiki/ESP32-S3-Knob-Touch-LCD-1.8) for the stock controls, schematic, and hardware demos.

To run firmware read from a knob instead of the stock ZIP, pass `--knob-firmware PATH` to `server.py`. Use an offset-zero ESP32-S3 image with the bootloader, partition table, OTA selection, and application slots, not a standalone app binary. To supply the knob's media files, also pass `--knob-sd PATH` with a 512 KiB to 512 MiB FAT image of whole 512-byte sectors. Larger cards need a smaller FAT image populated with their files because the browser loads the whole image into memory. The simulator does not write changes back to the supplied images.

The knob's stock firmware can expose its microSD card over USB through **Reboot to MSC** in its system settings. Use the USB-C orientation that shows the ESP32-S3 Serial/JTAG port. The knob switches modes without a visible USB disconnect, so Windows keeps showing the old serial port instead of the card. After the knob shows USB MSC, run `powershell -ExecutionPolicy Bypass -File simulator\knob-msc.ps1` and approve the administrator prompt. The script restarts only the knob's USB device so Windows detects the card. macOS doesn't need this step.

Keep complete device clones and card images local, for example in the ignored `simulator/.state/knob-device/` folder. A full flash image or SD card copy may contain credentials, settings, and personal files. Don't share it. For a firmware-only copy, leave device data partitions erased.

### Knob speed

The stock firmware keeps one core busy decoding MJPEG video and drawing LVGL screens, and ESP-EMU interprets every instruction. On an i7-11370H laptop it runs at about 0.2x real time, so the clock and globe appear about 40 seconds after load instead of 6 seconds. The status line shows the current rate. ESP-EMU 1.7.0 in the browser was no faster than 1.3.0, and lighter card videos either did not help or kept the clock from drawing. A native Linux build under WSL hasn't been compared fairly yet: its test run hit touch and calibration errors before timing out, so it gave no usable speed measurement.

Close old simulator tabs. A loaded page keeps emulating after the server stops, and each one takes a full CPU core. The knob page pauses itself while its tab is hidden and resumes when you return to it. To measure without a browser, run `node simulator\bench.mjs FLASH [SD] [SECONDS]`.

## Receive NMEA data

For a real TCP gateway, start the simulator with:

```powershell
.\simulator\.venv\Scripts\python.exe .\simulator\server.py --gateway-host 192.168.1.50 --gateway-port 1456
```

Open **Firmware settings**, then **Network Setup**. Keep the synthetic WiFi credentials and select **WiFi gateway**. For TCP, enter **192.168.4.1**, port **10110**; the bridge maps that endpoint to the gateway specified on the command line. Select the sender's format: YD RAW, Actisense NGT binary or SeaSmart. Save and reboot using the firmware's own controls.

For UDP, select UDP in the firmware and port **10110**. Send datagrams to the host's UDP port **10110**. The host UDP listener defaults to loopback; receiving from another computer requires explicit binding:

```powershell
.\simulator\.venv\Scripts\python.exe .\simulator\server.py --udp-bind 192.168.1.20
```

Use this computer's LAN interface address, and permit inbound UDP 10110 in Windows Firewall only on the intended private network. Management and firmware HTTP remain loopback-only. `--udp-port` changes the host port; `--guest-udp-port` changes the destination firmware port. Datagrams over 1472 bytes and full queues are rejected with a logged warning.

Only the configured TCP endpoint and its DNS name are forwarded. Arbitrary Internet access, multicast discovery, OTA downloads and other outbound UDP are not provided. The normal firmware web server is forwarded to **http://127.0.0.1:18746/**.

For a repeatable local source, run this in another terminal:

```powershell
.\simulator\.venv\Scripts\python.exe .\simulator\fixtures.py --format ydraw --transport tcp
```

The fixture sends engine instance 0 at **1500 RPM**. The other format options are `actisense` and `seasmart`; use `--transport udp` for datagrams. Match the format and transport in firmware settings. Configure a Number screen to show engine RPM.

### NMEA0183 TCP or UDP

With firmware that supports NMEA0183, the same bridge carries plain sentences without converting them into NMEA2000 frames. For the remote TCP relay, start:

```powershell
.\simulator\.venv\Scripts\python.exe .\simulator\server.py --gateway-host remote.rdsensing.com --gateway-port 12345
```

Replace `12345` with your assigned relay port. In the firmware's **Network Setup**, choose **TCP client (NMEA0183)**, enter the same hostname and port, keep the synthetic WiFi credentials, then **Save & Reboot**. Restarting the bridge with these arguments retains the flashed image, settings and SD; do not check the NVS-reset option.

Only the command-line hostname/IP and TCP port are permitted. DNS A queries for that hostname resolve inside the simulator to `192.168.4.1`; the bridge connects that virtual address to the real configured server. AAAA queries receive an empty answer; other hostnames are refused. A literal configured server IPv4 address also works. The existing `192.168.4.1:10110` alias is retained for NMEA2000 firmware.

For **UDP listener (NMEA0183)**, match the firmware port to `--guest-udp-port`, and send sentences to the host's `--udp-port` as above. Use `--format nmea0183` with `fixtures.py` for a deterministic 1500 RPM sentence source over either transport. For a local TCP fixture, start the bridge with its default host/port and enter `192.168.4.1:10110` in the firmware.

See the [firmware's supported sentences and display mappings](../docs/nmea0183.md). The simulator forwards bytes unchanged; unsupported or invalid sentences remain the firmware decoder's responsibility.

## Firmware changes, touch and storage

Rebuild and merge firmware normally, pause the simulator, then use **Import firmware and restart**. The input file is unchanged. The simulator copies it into 16 MiB flash and changes only its data partitions: first boot seeds synthetic WiFi credentials and network-only NMEA settings. Subsequent imports retain NVS and SPIFFS when the partition layout matches.

Drag on the display to use the firmware's swipe navigation. **Reset** reboots the emulated chip without erasing flash or SD. **Pause** saves state; **Resume** continues.

Flash and SD autosave every three wall-clock seconds while running. Use **Pause** and wait for confirmation before exporting or stopping the server. Export links download the last saved state. To restore a previous flash export, select it in the firmware file picker and use **Restore selected 16 MiB flash snapshot**; unlike a firmware update, this replaces settings too.

A blank formatted 16 MiB FAT16 SD card is created on first start. Import a FAT card image up to 16 MiB containing an `/assets` directory, or upload assets through the firmware's existing web page. The SD import replaces the entire simulated card; export it first if needed. Settings and SD images live in the ignored `.state` directory.

To clear NVS settings deliberately, check **Explicitly reset NVS settings** when importing, or start with `--firmware PATH --reset`. The SD card, including screen configurations stored there by the firmware, is not erased. Use `--board 4` for a V4 board profile; changing profiles requires resetting NVS so the cached board version matches.

## Limits and checks

The RTC follows host UTC, with its BCD year relative to 1970 to match this firmware's PCF85063 driver. IMU values are synthetic, not a calibrated motion model. Board models implement the registers used by this firmware, not every feature of each chip. The LCD renderer supports this project's normal 480x480 RGB565 PSRAM DMA configuration. Emulator faults and state-save failures stop execution rather than silently switching to fake readings or a UI mock.

Instruction emulation is slower than hardware. The first boot, firmware web pages and large asset operations may take longer. HTTP requests and UDP packets arriving before guest WiFi initialization are rejected with a warning; retry HTTP after boot. Radio behavior, display electrical timing, power use and real sensor behavior still need a board. This is a development tool, not a navigation instrument.

Feed network data at its normal live rate, not as an unthrottled file replay. Byte credits limit queued host-to-browser data to 256 KiB per TCP flow; UDP is limited to 32 queued packets. ESP-EMU's raw NAT API buffers bytes until the firmware reads them without exposing consumption credits, so each TCP flow is reset after 16 MiB of input to bound its worst-case memory use. This is reported explicitly; the firmware gateway reconnects automatically. There are at most 16 TCP flows. Firmware HTTP uploads also have this per-connection limit.

Run the focused checks from the repository root:

```powershell
.\simulator\.venv\Scripts\python.exe -m unittest discover -s .\simulator -p "test_*.py" -v
node --test .\simulator\test_board.mjs .\simulator\test_knob.mjs
```

Runtime API references: [ESP-EMU browser/network APIs](https://github.com/espressif/esp-emulator/blob/v1.3.0/docs/guides/BROWSER.md), [virtual peripheral protocol](https://github.com/espressif/esp-emulator/blob/v1.3.0/proto/esp_cosim.proto), [supported hardware](https://github.com/espressif/esp-emulator/blob/v1.3.0/docs/guides/FEATURES.md). Dependencies retain their own licenses; see [third-party notices](../THIRD-PARTY-NOTICES.md).
