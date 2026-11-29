# CLAUDE.md - XIAO HaLow-to-Wi-Fi bridge (Byron's fork)

HaLow (802.11ah) STA + 2.4 GHz AP with NAPT on a Seeed XIAO ESP32-S3 with the Morse Micro MM6108 HaLow
module. Part of Byron's OpenMANET / HaLow mesh work for search-and-rescue and tactical use, so the
priorities are **link stability, fast recovery and field-fixability** over features.
`README.md` is the user-facing documentation; keep it in step when behaviour or settings change.

## Repo and branches
- Upstream (`origin`): `gtgreenw/Xiao-Halow-to-WiFi-Bridge` (Gavin Greenwood). **Never push to origin.**
- Byron's fork (`fork`): `nbpitts/Xiao-Halow-to-WiFi-Bridge`, working branch `halow-bridge-stability`.
  Run `git fetch --all` and `git status -sb` before editing.
- The repo is the whole MM-IoT-SDK (v2.6.4-esp32, see `VERSION.md`). **The bridge app is only
  `examples/iperf/`** (kept under its upstream name). Everything in `framework/` and the other `examples/` is
  vendor SDK code: read it for reference, don't change it unless there's no other way, and say so if you do.

## Where the code is (`examples/iperf/main/src/`)
| File | Role |
|---|---|
| `iperf.c` | `app_main`: settings → HaLow/IP stack init → 2.4 GHz AP + web UI → HaLow connect → optional iperf |
| `mm_app_common.c/h` | HaLow init, reconnect supervisor task (15 s, then 1-2-4…5 min backoff), LED, RSSI, factory-reset button |
| `mm_app_loadconfig.c` | Feeds settings into mmwlan/mmipal; disables HaLow power save |
| `nat_router.c` | 2.4 GHz AP (192.168.4.1), DHCP server, NAPT, makes HaLow the default netif |
| `dns_forwarder.c` | DNS on 192.168.4.1 forwarded over HaLow, TTL cache (10 s-5 min) |
| `settings.c/h` | NVS namespace `bridge`: load, validate, save; invalid stored values fall back to defaults |
| `web_config.c` | HTTP server and web UI (EN/ES/ZH), live status, optional page password |

Hardware facts: user LED GPIO 21 (active low: 0 = on), BOOT button GPIO 0 (hold 5 s while running = factory reset).

## Build, flash, monitor
```bash
. ~/esp/esp-idf/export.sh                      # ESP-IDF (lock file says 5.1.1)
export MMIOT_ROOT=~/Xiao-Halow-to-WiFi-Bridge  # CMake refuses to configure without it
cd ~/Xiao-Halow-to-WiFi-Bridge/examples/iperf
idf.py set-target esp32s3                      # first build only
idf.py build
idf.py -p /dev/ttyACM0 flash monitor           # XIAO native USB; check `ls /dev/ttyACM*` first
```
- `sdkconfig.defaults*` only apply when `sdkconfig` is generated: after changing one, `rm sdkconfig` before
  building. TCP buffer presets: `sdkconfig.defaults` (large, 50 KB, default), `.medium` (32 KB), `.small` (16 KB).
- iperf server is off by default: `idf.py menuconfig` → HaLow Bridge.
- Optional build-time country: `idf.py -DCOUNTRY_CODE=US build` (the web UI / NVS value wins once saved).
- A clean build is the minimum check for any change. Flashing and testing on hardware is Byron's step: give him
  the exact commands and what to look for in the serial log, and ask before flashing a board yourself.

## Rules
- **Never read or print `examples/iperf/main/src/bridge_secrets.h`** (real network credentials, git-ignored).
  Edit `bridge_secrets.h.example` for template changes. No real SSIDs, passphrases or locations in commits.
- Keep the AP + web UI starting **before** HaLow connects. Wrong HaLow credentials must always be fixable from
  http://192.168.4.1, and a factory reset must always work.
- New settings go through `settings.c`: default, validation, NVS key (≤15 chars), web form, all three languages,
  and README.
- Prefer small, reviewable commits on `halow-bridge-stability`, one fix per commit, with what it fixes and how
  it was tested.

## Gotchas (learned the hard way; the comments in the code explain each)
- **mmwlan calls block.** Never call them from a callback or the FreeRTOS timer task; reconnects run in the
  supervisor task.
- **lwIP state changes belong on the tcpip thread** (`tcpip_callback`, as in `fix_halow_routing_cb`).
- `CONFIG_ESP_NETIF_BRIDGE_EN=y` is required: the HaLow netif's `netif->state` belongs to the Morse driver, and
  without it esp_netif's DHCP/IPv6 hooks crash when HaLow gets an address after the AP is up.
- NAPT comes from sdkconfig (`CONFIG_LWIP_IP_FORWARD`, `CONFIG_LWIP_IPV4_NAPT`, `CONFIG_LWIP_L2_TO_L3_COPY`).
  Don't add `IP_NAPT=1` in CMake: it redefines it and breaks the build.
- HaLow power save is deliberately off: with doze on, frames for sleeping clients (ARP, replies) get lost.
- FreeRTOS timer task priority 10 (above mmosal tasks) and stack 3072: timer callbacks print to the console.
- Web server: stack 6144 (page render uses ~2.5 KB), LRU purge on (phones hold sockets open), each response
  chunk must be < 1 KB, cross-site form posts rejected via the Origin header.
- WPA2 passphrases must be 8-63 characters or the AP won't start; validation enforces this.
