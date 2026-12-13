# ESP32-WiFi-StressTest

A two-node hardware stress-test suite designed to detect defective ESP32 modules with marginal RF circuits, unstable 40 MHz crystal oscillators (thermal drift), or weak 3.3V LDO voltage regulators.

## Why This Exists
Some cloned or degraded ESP32 modules pass basic firmware flashing and work fine as Wi-Fi clients (`STA`), yet fail intermittently when hosting a `SoftAP` (Captive Portal). Typical symptoms include:
- Smartphones getting stuck at **"Obtaining IP address..."** (DHCP timeout) and disconnecting.
- Repeatedly prompting for an already saved Wi-Fi password (WPA2 4-way handshake failure).
- Degrading after 1–2 minutes of warm-up, especially following a **hot Reset (`EN`)** at 240 MHz and maximum TX power (`19.5 dBm`).

## Project Structure
```text
ESP32-WiFi-StressTest/
+-- README.md
+-- .gitignore
+-- dut/
¦   +-- platformio.ini
¦   L-- src/
¦       L-- main.cpp      # Firmware for the Device Under Test (DUT)
L-- tester/
    +-- platformio.ini
    L-- src/
        L-- main.cpp      # Firmware for the known-good reference Tester
```

## How It Works
The setup uses two ESP32 boards placed ~0.5–1 m apart:
1. **DUT (`env:dut`):** Runs at `240 MHz`, `WIFI_PS_NONE` (`WiFi.setSleep(false)`), and maximum TX power (`19.5 dBm`), hosting a SoftAP (`ESP_RF_TEST`) and a UDP echo server on port `4210`. Monitors brownout resets and client disconnects.
2. **Tester (`env:tester`):** Continuously runs 5-cycle test batches. Each cycle performs a cold WPA2 + DHCP connection from scratch, measures IP acquisition latency and RSSI, and bursts 50 UDP ping packets to measure packet loss. After each batch, it sends `RESULT:PASS` or `RESULT:FAIL` back to the DUT.

## Building and Uploading (PlatformIO)
Connect both boards via USB and flash each environment to its corresponding COM port:

```bash
# Flash the reference Tester board
pio run -e tester -t upload --upload-port COM4

# Flash the Device Under Test (DUT)
pio run -e dut -t upload --upload-port COM3
```
*(Alternatively, switch between `env:tester` and `env:dut` using the PlatformIO environment switcher in VS Code).*

## LED Status Indicators (`GPIO 2`)

| Board | LED Behavior | Meaning |
| :--- | :--- | :--- |
| **DUT** | Fast blink (`150 ms`) | Waiting for tester, or test **FAILED** (`Brownout`, DHCP drop, or packet loss > 2%) |
| **DUT** | Slow blink (`1000 ms`) | Test **PASSED** |
| **Tester** | Slow blink (`1000 ms`) | Searching for DUT SoftAP |
| **Tester** | Short flashes | Active test batch in progress |
| **Tester** | Solid ON (`3 s`) | Last batch **PASSED** |
| **Tester** | Fast blink (`150 ms`, `3 s`) | Last batch **FAILED** |

## Recommended Rejection Procedure (Hot-Reset Test)
1. Power both boards and let them run for **2–3 minutes** to reach operating temperature under full RF/CPU load.
2. Press the **`EN` (Reset)** button on the DUT to trigger a hot boot RF calibration.
3. Observe the LEDs or Serial Monitor (`115200 baud`): healthy modules continue passing batches (`0%` packet loss, DHCP `< 1500 ms`), while defective units fail immediately after hot reset.

## Credits
Diagnostic methodology, RF/power failure analysis, and test firmware co-developed with **Google Gemini** (AI assistant).
