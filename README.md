# ESP32-WiFi-StressTest (v0.0.2)

**Language:** English | [Русский](README.ru.md)

A dual-node hardware test bench designed to uncover faulty or marginal ESP32 boards—including modules with thermally drifting 40 MHz crystals, weak 3.3 V LDO regulators, degraded RF paths, or defective CPU/SRAM/Flash chips.

## Why Boards Fail in Real Deployments
Substandard or worn ESP32 modules often pass basic flashing and work fine in station mode (`STA`), yet break down as access points (`SoftAP` / Captive Portal):
- Client devices hang while waiting for a DHCP lease.
- WPA2 4-way handshakes time out and reject valid passwords.
- Beacon visibility and UDP throughput collapse under full load (`240 MHz`, `19.5 dBm`) or after a warm reboot.

## Project Structure
- `dut/` — Target firmware (`v0.0.2`): runs `SoftAP` + Captive Portal load (`WIFI_AP_STA`, DNS/HTTP, dual-core background stress), UDP echo on port `4210`, hardware diagnostics (`cpu_test`, `mem_test`), system telemetry (`dut_sys` reporting firmware, chip revision, Arduino core, and ESP-IDF versions), and ARP-based MAC session locking.
- `tester/` — Controller firmware (`v0.0.2`): handles automatic DUT discovery, failure reason diagnostics (`NO_SSID`, `CONNECT_FAILED`, DHCP timeouts), two-stage testing, `BUSY:<MAC>` conflict handling, and 100-point scoring (`bench_stats`).

## Framework Sensitivity Note (Arduino 2.x vs 3.x)
Testing across real hardware batches shows three distinct board grades:
1. **Reference Grade:** Passes on both `espressif32@6.13.0` (Arduino 2.0.17 / IDF 4.4) and Arduino 3.x (IDF 5.x) with 95–100 points.
2. **Marginal LDO / Crystal:** Fails under tight `loop()` load on `espressif32@6.13.0`, though newer PHY compensation in Arduino 3.x may mask the hardware weakness.
3. **Hard Hardware Defect:** Fails on both Arduino 2.x and Arduino 3.x regardless of `loop()` delays.

For strict quality control of boards intended for Arduino 2.x / AutoConnect deployments, build `dut/` with `platform = espressif32@6.13.0`.

## Test Workflow & Grading

### 1. Lock & Stage 1 (180 s + Hot Reboot)
- The controller sets the target board to peak load (`240 MHz`, no modem sleep, `19.5 dBm`) and locks the session by ARP MAC address (`BUSY:<MAC>` is returned to any competing controller).
- After 180 seconds of 5-cycle batches (WPA2 + DHCP timing, 50 UDP pings, CPU/MEM checks), the target reboots hot (`CMD:REBOOT`) with its RTC profile intact, followed by 3 verification batches.

### 2. Stage 2 (6-Preset Matrix)
- Loops continuously across 6 configurations (`240/160/80 MHz`, modem sleep `OFF/ON`, `19.5/11.0 dBm`) and prints cumulative pass rates, latency, and temperature drift (`dT`).

### 3. RSSI-Independent Scoring (0–100)
- Starts at `100` points; deducts `-5` per `1%` UDP loss (max `-50`), `-1` per `80 ms` average handshake above `1250 ms` (max `-25`), `-1` per `150 ms` jitter above `700 ms` (max `-15`), and `-5` per dropped cycle (max `-10`).
- **Grades:** `90–100` (**A / PASS**), `75–89` (**B / PASS**), `60–74` (**C / PASS**), `< 60` or critical hardware/loss thresholds (**F / FAIL**).

## Build & LED Guide
- Upload with PlatformIO (`pio run -d tester -t upload` / `pio run -d dut -t upload`) and open serial monitor at `115200` baud.
- **GPIO 2 LED:** Fast blink (`150 ms`) = idle/fail/busy; slow pulse (`1000 ms`) = scanning/passed; steady (`2 s`) = batch passed.

## Credits
Stress-testing methodology, RF/LDO failure diagnostics, and firmware co-developed with **Google Gemini**.

