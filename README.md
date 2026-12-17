# ESP32-WiFi-StressTest

**Language:** English | [Ðóññêèé](README.ru.md)

A two-board hardware test bench built to spot defective or worn-out ESP32 modules—such as boards with drifting 40 MHz crystals, weak 3.3 V LDO regulators, degraded RF paths, or faulty CPU/SRAM/Flash chips.

## Target Symptoms
Counterfeit or degraded ESP32 boards often flash normally and work as Wi-Fi stations (`STA`), yet fail when acting as an access point (`SoftAP` / Captive Portal):
- Client devices stall while requesting a DHCP address.
- Saved Wi-Fi passwords get rejected due to WPA2 4-way handshake timeouts.
- UDP packet loss spikes after 1–3 minutes of thermal warm-up and a warm reboot under full load (`240 MHz`, `WIFI_PS_NONE`, `19.5 dBm`).

## Repository Layout
- `dut/` — Target firmware running a SoftAP, UDP echo server on port `4210`, `cpu_test` / `mem_test` diagnostics, `RTC_NOINIT_ATTR` profile storage, and MAC session locking.
- `tester/` — Reference controller firmware handling automatic DUT detection, two-stage stress testing, `BUSY:<MAC>` conflict reporting, and 100-point grading (`bench_stats`).

## How the Bench Works

### 1. Auto-Detection & Session Lock
- When a new `BSSID` appears, the tester resets its counters and forces the DUT into peak load (`CMD:CFG:240,0,78` > `240 MHz`, `WIFI_PS_NONE`, `19.5 dBm`), waiting for `ACK_CFG`.
- The DUT saves the first tester's MAC address in `RTC_NOINIT_ATTR` and keeps the lock across warm reboots. Any second tester trying to connect receives `BUSY:<OWNER_MAC>` until the active tester stays idle for 30 seconds.

### 2. Stage 1: 3-Minute Warm-Up & Hot Reboot
1. **Thermal Load (180 s):** Runs 5-cycle batches. Each cycle performs a cold connection (`WiFi.persistent(false)`, `WiFi.disconnect(false, false)`), times the WPA2 + DHCP handshake, and sends 50 UDP ping packets. Batch 1 also triggers `CMD:CPUTEST` and `CMD:MEMTEST`.
2. **Hot Reboot:** After 180 seconds, the tester sends `CMD:REBOOT`. Because the `240 MHz / PS_NONE / 19.5 dBm` profile survives in RTC memory, RF calibration runs hot.
3. **Verification (3 Batches):** Measures post-reboot stability to compute the final score.

### 3. Stage 2: Continuous 6-Preset Matrix
Once Stage 1 finishes, the tester loops through 6 configurations (`240/160/80 MHz`, modem sleep `OFF/ON`, and `19.5/11.0 dBm` TX power) and prints a cumulative summary to the serial console.
## Scoring & Rejection Criteria (RSSI-Independent)
Board quality is scored from **0 to 100** after Stage 1 without depending on distance (`RSSI`):
- **Base Score:** `100` points.
- **UDP Packet Loss:** `-5` points per `1%` packet loss (up to `-50` points).
- **Mean WPA2 + DHCP Latency:** `0` penalty up to `1250 ms`, then `-1` point per `80 ms` above `1250 ms` (up to `-25` points).
- **Connection Jitter (`Max - Min`):** `0` penalty up to `700 ms` (tolerates normal 2.4 GHz air collisions), then `-1` point per `150 ms` (up to `-15` points).
- **Dropped Cycles:** `-5` points per failed connection cycle (up to `-10` points).
- **Hard FAIL Overrides:** Any `CPU/MEM` hardware error, post-reboot batch pass rate `< 65%`, total UDP loss `> 10%`, or cycle success rate `< 90%` forces `FAIL` (`Grade F`).

### Grade Scale
- **90–100 — PASS (Grade A):** Reference-grade unit; stable 40 MHz crystal, fast DHCP, zero hot-reboot loss.
- **75–89 — PASS (Grade B):** Good working unit; minor thermal latency drift under peak load.
- **60–74 — PASS (Grade C):** Marginal unit; noticeable thermal drift, avoid for critical deployments.
- **0–59 — FAIL (Grade F):** Defective unit; unstable RF path, weak 3.3 V LDO, or post-reboot drops.

## Flashing & Serial Output
Use PlatformIO to upload each firmware environment to its respective USB serial port, then open the tester monitor at `115200` baud:

```bash
pio run -d tester -t upload --upload-port COM4
pio run -d dut -t upload --upload-port COM3
```

## Onboard LED Indicators (GPIO 2)
- **DUT — Fast flash (`150 ms`):** Waiting for a tester or Stage 1 failed (`FAIL`).
- **DUT — Slow pulse (`1000 ms`):** Stage 1 passed (`PASS`).
- **Tester — Slow pulse (`1000 ms`):** Scanning for the target SoftAP.
- **Tester — Short flickers:** Active connection and UDP ping burst running.
- **Tester — Steady on (`2 s`):** Current batch succeeded.
- **Tester — Fast flash (`150 ms`):** Batch failed or target is locked by another tester (`BUSY`).

## Credits
Stress-testing methodology, RF/LDO failure diagnostics, and firmware co-developed with **Google Gemini**.
