# Third-party code and licences

## dennispg/esphome-fastcon

- Source: https://github.com/dennispg/esphome-fastcon (commit `2ad7304`, Nov 2026)
- Licence: MIT
- Used in: `firmware/lib/aether_core/src/aether/fastcon_codec.cpp` and `fastcon_codec.h`: the FastCon
  packet layout, CRC, whitening, encryption and light-data format, adapted to fixed buffers without
  ESPHome. The advertising timing and newest-wins queue in `brmesh_driver.cpp` follow its design.

```
MIT License

Copyright (c) 2025 Dennis George

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Inside the firmware images

The released images (the installer's, the update files and the files on the releases page) are
built with PlatformIO `espressif32` 6.9.0 and link the components below. None of their source is
in this repo. This file and `LICENSE` are published beside the images.

| Component | Licence | Notes |
| --- | --- | --- |
| ESP32 Arduino core, with its WiFi, WebServer, DNSServer, ESPmDNS, ETH, Preferences, Update, HTTPClient, WiFiClientSecure and LittleFS libraries | LGPL-2.1 | Satisfied by publishing this project's full source, so the firmware can be rebuilt against another copy of the core |
| ESP-IDF (the framework under the Arduino core, and the second-stage bootloader in the full USB images) | Apache-2.0 | Espressif Systems |
| Bluetooth controller and host (Bluedroid) | Apache-2.0 | Part of ESP-IDF |
| FreeRTOS kernel | MIT | Part of ESP-IDF |
| lwIP (TCP/IP) | BSD-3-Clause | Part of ESP-IDF |
| Mbed TLS (TLS for the update download, AES-CCM for the cluster link and Sidus Mesh) | Apache-2.0 | Part of ESP-IDF |
| Root certificate bundle (Mozilla's list, for the update download) | MPL-2.0 | Part of the Arduino core |
| littlefs, through esp_littlefs (the show's storage) | BSD-3-Clause, MIT | Part of the Arduino core |
| newlib (C library) | BSD-style licences | Part of the toolchain |
| ArduinoJson 7.2.1 (Benoit Blanchon) | MIT | Settings, show and the page's JSON API |
| dennispg/esphome-fastcon (adapted) | MIT | See above |

The component list follows the notices the ESP32 Arduino core and ESP-IDF ship with; their full
licence texts are in those projects.

## Tools (not in the images)

| Tool | Licence | Notes |
| --- | --- | --- |
| Unity test framework | MIT | Native tests only |
| ESP Web Tools (the web installer's flasher) | Apache-2.0 | Served with the installer from this project's own site (one pinned version, checked against npm's hash when a release is published; A-154). Its bundle includes esptool-js (Apache-2.0), Lit (BSD-3-Clause), Material Web (Apache-2.0), the Improv Wi-Fi SDK (Apache-2.0) and tslib (0BSD); its licence file is copied beside it |
| esptool | GPL-2.0-or-later | Run by `flash.py` and `flash.ps1` and by the build; not redistributed |
| PlatformIO Core | Apache-2.0 | Build tool |

## Reference only (no code copied)

- KDragon75/fastcon: no licence. Its protocol notes are the source of the pairing facts (wake,
  identity advertisement, provision command) and the two captured packets used as test vectors.
- ArcadeMachinist/brMeshMQTT: no licence
- Mooody's FastCon protocol write-up
