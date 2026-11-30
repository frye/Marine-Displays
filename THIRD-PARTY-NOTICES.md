# Third-party notices

Marine Displays is licensed under the PolyForm Noncommercial License 1.0.0 (see [LICENSE.md](LICENSE.md)). It is built with the open-source components below, which keep their own licences. Those licences still apply to those parts, including inside the firmware `.bin` files.

| Component | Used for | Licence |
|---|---|---|
| [NMEA2000 library](https://github.com/ttlappalainen/NMEA2000) by Timo Lappalainen | NMEA 2000 message handling | MIT |
| [LVGL](https://github.com/lvgl/lvgl) | Display graphics | MIT |
| [ArduinoJson](https://github.com/bblanchon/ArduinoJson) by Benoit Blanchon | JSON parsing | MIT |
| [arduinoWebSockets](https://github.com/Links2004/arduinoWebSockets) by Markus Sattler | Signal K WebSocket connection | LGPL-2.1 |
| [ESP32_Display_Panel](https://github.com/esp-arduino-libs/ESP32_Display_Panel), [ESP32_IO_Expander](https://github.com/esp-arduino-libs/ESP32_IO_Expander), [esp-lib-utils](https://github.com/esp-arduino-libs/esp-lib-utils) by Espressif (copies in `lib/`, licence files included) | Display and I/O drivers | Apache-2.0 |
| [Arduino core for ESP32](https://github.com/espressif/arduino-esp32) by Espressif | Framework | LGPL-2.1 |
| [ESP Web Tools](https://github.com/esphome/esp-web-tools) by ESPHome | Browser installer (loaded by the installer page) | Apache-2.0 |
| [Signal K logo](https://github.com/SignalK/signalk-server) | Installer page badge | Apache-2.0 |
| [ESP-EMU](https://github.com/espressif/esp-emulator) by Espressif (downloaded separately by the simulator) | Browser ESP32-S3 instruction and peripheral emulation; bundled protocol bindings | Apache-2.0 |
| [aiohttp](https://github.com/aio-libs/aiohttp) | Local simulator HTTP and WebSocket bridge | Apache-2.0 |
| [ESP-IDF NVS partition generator](https://github.com/espressif/esp-idf/tree/master/components/nvs_flash/nvs_partition_generator) | Simulator-only initial settings image | Apache-2.0 |
| [pyfatfs](https://github.com/nathanhi/pyfatfs) | Simulator SD card formatting | MIT |

The full text of each licence is in the linked project.
