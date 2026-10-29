# HaLow Bridge (Xiao ESP32-S3)

A **HaLow-to-Wi‑Fi bridge** for the Seeed Studio XIAO ESP32-S3 with Morse Micro HaLow. The device connects to a HaLow (802.11ah) access point as a station, then runs a 2.4 GHz Wi‑Fi AP with NAT so phones and laptops can reach the HaLow network and the internet through it.

Based on the [Morse Micro MM-IoT-SDK](https://github.com/MorseMicro/MM-IoT-SDK) iperf example, extended with web configuration, NAPT, DNS forwarding, and multi-language support.

## Features

- **HaLow STA** — Connects to a HaLow AP (e.g. 900 MHz) using SSID and passphrase from the web UI or NVS.
- **2.4 GHz AP** — Creates a Wi‑Fi AP; clients get DHCP and are NAT'd over the HaLow link.
- **Always reachable** — The AP and web UI start before HaLow connects, so wrong HaLow credentials can always be fixed from the web page.
- **Web configuration** — Connect to the device's AP and open **http://192.168.4.1** to set:
  - HaLow SSID, passphrase and country code
  - 2.4 GHz AP SSID, password, channel, maximum clients and security (WPA2 or WPA2/WPA3)
  - Upstream DNS server (blank = use the HaLow network's DNS)
  - Optional password for the web page
  - Language (English, Spanish, 中文)
- **Live status** — HaLow link, RSSI, IP/gateway, client count and uptime update every 5 s without reloading the form. RSSI is also printed to the serial console every 15 s.
- **Input checking** — Invalid values (e.g. a Wi‑Fi password under 8 characters, unknown country code) are rejected with a message instead of being saved, and bad stored values fall back to defaults at boot.
- **Factory reset** — Hold the **BOOT** button for 5 seconds while the bridge is running (the LED goes solid) to erase all settings.
- **LED status** — On the XIAO user LED (GPIO 21): **1 blink** every 10 s = connected, **3 blinks** every 10 s = disconnected (saves battery).
- **Auto-reconnect** — If the HaLow link goes down, the device retries after 15 s, then backs off (1, 2, 4, up to 5 minutes) until it reconnects.
- **DNS forwarding with cache** — Client DNS (to 192.168.4.1) is forwarded over HaLow; answers are cached for their TTL (10 s to 5 min) to save airtime.

## Hardware

- **Seeed Studio XIAO ESP32-S3** (or compatible ESP32-S3 board)
- **Morse Micro HaLow** module (e.g. MM6108-EVB or integrated HaLow board)
- This example is part of the MM-IoT-SDK and expects the framework's HaLow/SPI integration.

## Prerequisites

- [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/) v5.x (or version required by the MM-IoT-SDK)
- Environment variable **`MMIOT_ROOT`** set to the path of this repo (the directory that contains `framework/`, `examples/`, etc.)

## Building

From this repo root:

```bash
cd examples/iperf
export MMIOT_ROOT=/path/to/this/repo   # the directory that contains framework/ and examples/
idf.py set-target esp32s3
idf.py build
```

If you change any `sdkconfig.defaults*` file, delete `examples/iperf/sdkconfig` first; the defaults only apply when `sdkconfig` is generated.

### Your own default credentials

To bake your own network names and passwords into the firmware without committing them, copy `examples/iperf/main/src/bridge_secrets.h.example` to `bridge_secrets.h` in the same folder and edit it. `bridge_secrets.h` is git-ignored. These defaults are used until settings are saved from the web UI, and again after a factory reset.

### iperf (optional)

The iperf throughput server is off by default. Enable it under `idf.py menuconfig` → **HaLow Bridge** → *Run iperf server for throughput testing*.

## Flashing and monitor

```bash
idf.py -p /dev/your_port flash monitor
```

Replace `/dev/your_port` with the correct serial port (e.g. `COM3` on Windows).

## Usage

1. **Power the device** — It connects to the configured HaLow AP (defaults: SSID `Halow1`, passphrase `letmein111`, unless set in `bridge_secrets.h`).
2. **Connect to its Wi‑Fi** — From a phone or laptop, join the 2.4 GHz AP (default SSID `XIAO_S3_HALOW`, password `letmein111`).
3. **Open the web UI** — In a browser go to **http://192.168.4.1**.
4. **Change settings** — Edit the settings and click **Save**, or **Save and reboot** to apply them right away. Password fields are always shown empty; leave them blank to keep the current password.
5. **Reboot** — Use the "Reboot device" button on the page when needed.

If you set a web page password, the browser asks for it (any user name works). If you forget it, use the factory reset.

## TCP buffer size (Small / Medium / Large)

Buffer size is chosen at **build time** via `sdkconfig.defaults` in `examples/iperf/`; the web page shows the size the firmware was built with.

| Option   | Config file                  | TCP window | Use when        |
|----------|------------------------------|------------|-----------------|
| Small    | `sdkconfig.defaults.small`   | 16 KB      | Low memory use  |
| Medium   | `sdkconfig.defaults.medium`  | 32 KB      | Balanced        |
| Large    | `sdkconfig.defaults` (default) | 50 KB   | Best throughput |

To use Small or Medium, copy the matching file over `sdkconfig.defaults` in `examples/iperf/`, delete the generated `sdkconfig`, then build:

```bash
cd examples/iperf
cp sdkconfig.defaults.small sdkconfig.defaults
rm -f sdkconfig
idf.py build
```

## LED (GPIO 21)

- **1 blink** every 10 seconds → HaLow **connected**
- **3 blinks** every 10 seconds → HaLow **disconnected** or connecting  

Runs only every 10 s to save battery.

## Project structure (HaLow bridge sources)

All under `examples/iperf/main/src/`:

| File              | Role                                      |
|-------------------|-------------------------------------------|
| `iperf.c`         | App entry: starts AP, HaLow, optional iperf |
| `mm_app_common.c` | HaLow init, reconnect supervisor, LED, RSSI, factory reset |
| `nat_router.c`    | 2.4 GHz AP, NAPT, default route, DNS      |
| `dns_forwarder.c` | DNS forwarder for client internet access |
| `settings.c/h`    | NVS load/save and validation of settings  |
| `web_config.c`    | HTTP server and web UI (EN/ES/ZH)         |

## License

Apache License 2.0. See [examples/iperf/LICENSE](examples/iperf/LICENSE).

**Built by [Gavin Greenwood](https://github.com/gtgreenw)**
