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

## Build dependencies (not redistributed in this repo)

| Dependency | Licence | Notes |
| --- | --- | --- |
| ESP32 Arduino core (via PlatformIO `espressif32` 6.9.0) | LGPL-2.1 | Satisfied by publishing full source |
| ESP-IDF Bluetooth (Bluedroid) | Apache-2.0 | Part of the ESP32 core |
| Unity test framework (native tests only) | MIT | Not linked into the firmware |
| ArduinoJson 7.2.1 (Benoit Blanchon) | MIT | Settings storage and the setup page's JSON API; compiled into the firmware, so its MIT notice ships with binaries |
| ESP32 Arduino WiFi, WebServer, DNSServer, ESPmDNS, ETH, Preferences | LGPL-2.1 | Part of the ESP32 core |

## Reference only (no code copied)

- KDragon75/fastcon: no licence. Its protocol notes are the source of the pairing facts (wake,
  identity advertisement, provision command) and the two captured packets used as test vectors.
- ArcadeMachinist/brMeshMQTT: no licence
- Mooody's FastCon protocol write-up
