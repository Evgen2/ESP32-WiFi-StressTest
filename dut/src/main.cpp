/**
 * @file main.cpp
 * @brief Device Under Test (DUT) firmware for ESP32-WiFi-StressTest.
 *
 * Hosts a SoftAP at 240 MHz, WIFI_PS_NONE, and max TX power (19.5 dBm)
 * with a UDP echo server, brownout/disconnect diagnostics,
 * dynamic RTC-persisted hardware profiles (CPU frequency, Modem Sleep, TX power),
 * remote hot-reboot, and on-demand CPU/FPU/ChipInfo + SRAM/Flash/PSRAM diagnostics.
 *
 * Diagnostic methodology and test suite co-developed with Google Gemini (AI assistant).
 * Repository: hhttps://github.com/Evgen2/ESP32-WiFi-StressTest
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <esp32-hal-cpu.h>
#include "dut_sys.h"
#include "mem_test.h"
#include "cpu_test.h"

const char* AP_SSID = "ESP_RF_TEST";
const char* AP_PASS = "12345678";
const uint16_t UDP_PORT = 4210;
const int LED_PIN = 2;


WiFiUDP udp;
WebServer webServer(80);
DNSServer dnsServer;

volatile uint32_t disconnectCount = 0;
uint32_t udpEchoCount = 0;
bool brownoutDetected = false;
bool testPassed = false;
bool rebootRequested = false;

MemTestResult lastMemRes;
CpuTestResult lastCpuRes;

void onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_AP_STACONNECTED) {
    const uint8_t* mac = info.wifi_ap_staconnected.mac;
    bool alreadyOwner = (rtcProfile.hasOwner && memcmp(rtcProfile.ownerMac, mac, 6) == 0);

    if (tryLockOwnerMac(mac)) {
      if (!alreadyOwner) {
        Serial.printf("[LOCK] Активный тестер закреплён: %02X:%02X:%02X:%02X:%02X:%02X\n",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
      }
    } else {
      Serial.printf("[BLOCK] Клиент %02X:%02X:%02X:%02X:%02X:%02X подключён (владелец: %02X:%02X:%02X:%02X:%02X:%02X)\n",
                    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                    rtcProfile.ownerMac[0], rtcProfile.ownerMac[1], rtcProfile.ownerMac[2],
                    rtcProfile.ownerMac[3], rtcProfile.ownerMac[4], rtcProfile.ownerMac[5]);
    }
  } else if (event == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED) {
    disconnectCount = disconnectCount + 1;
  }
}

void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  Serial.begin(115200);
  delay(400);

  initRtcProfile();
//  startCore0StressLoad();
  // Устанавливаем частоту CPU из профиля строго ДО инициализации Wi-Fi
  setCpuFrequencyMhz(rtcProfile.cpuMhz);

  Serial.printf("\n=== DUT START | CPU: %lu MHz | Sleep: %s | TargetTx: %d ===\n",
                rtcProfile.cpuMhz,
                rtcProfile.sleepEnabled ? "ON" : "OFF",
                rtcProfile.txPower);

  Serial.printf("[SYS] %s\n", getSystemVersionsString().c_str());

  if (rtcProfile.hasOwner) {
    Serial.printf("[LOCK] Удержание сессии за тестером: %02X:%02X:%02X:%02X:%02X:%02X\n",
                  rtcProfile.ownerMac[0], rtcProfile.ownerMac[1], rtcProfile.ownerMac[2],
                  rtcProfile.ownerMac[3], rtcProfile.ownerMac[4], rtcProfile.ownerMac[5]);
  }

  if (esp_reset_reason() == ESP_RST_BROWNOUT) {
    brownoutDetected = true;
    Serial.println("[FAIL] Reset reason: BROWNOUT!");
  }

  // Первичная самодиагностика CPU/FPU и памяти
  lastCpuRes = runCpuAndChipTest();
  lastMemRes = runFullMemoryTest();
  Serial.printf("[CPU] %s\n", formatCpuTestReport(lastCpuRes).c_str());
  Serial.printf("[MEM] %s\n", formatMemTestReport(lastMemRes).c_str());
///////////////////////////////
  WiFi.onEvent(onWiFiEvent);
  WiFi.mode(WIFI_AP_STA); // Воспроизводим режим AutoConnect (AP + STA)
  WiFi.setAutoReconnect(false);

  if (!WiFi.softAP(AP_SSID, AP_PASS, 1, 0, 4)) {
    Serial.println("[FAIL] Не удалось поднять SoftAP!");
    while (true) {
      digitalWrite(LED_PIN, !digitalRead(LED_PIN));
      delay(150);
    }
  }

  delay(200);
  WiFi.setSleep(rtcProfile.sleepEnabled != 0);
  WiFi.setTxPower((wifi_power_t)rtcProfile.txPower);

  // Запускаем DNS и HTTP серверы Captive Portal для создания штатной фоновой нагрузки стека lwIP
  dnsServer.start(53, "*", WiFi.softAPIP());
  webServer.onNotFound([]() {
    webServer.send(200, "text/plain", "DUT Captive Portal Load");
  });
  webServer.begin();

  udp.begin(UDP_PORT);

  Serial.printf("[OK] SoftAP '%s' готова. IP: %s | ActualTx: %d\n",
                AP_SSID, WiFi.softAPIP().toString().c_str(), WiFi.getTxPower());
}

void loop() {
  runBackgroundCore1Load();
  dnsServer.processNextRequest();
  webServer.handleClient();

  int packetSize = udp.parsePacket();
  if (packetSize > 0) {
    char buf[80];
    int len = udp.read(buf, sizeof(buf) - 1);
    if (len > 0) {
      buf[len] = '\0';
      IPAddress remIP = udp.remoteIP();
      uint16_t remPort = udp.remotePort();
      
   char busyMsg[48];
   if (!checkAndLockSenderIp(remIP, busyMsg, sizeof(busyMsg))) {
     udp.beginPacket(remIP, remPort);
     udp.write((uint8_t*)busyMsg, strlen(busyMsg));
     udp.endPacket();
     Serial.printf("[REJECT] Пакет '%s' отклонён от %s\n", buf, remIP.toString().c_str());
     return;
   }

      if (strncmp(buf, "CMD:CFG:", 8) == 0) {
        // Формат: CMD:CFG:<freq>,<sleep>,<txPower>
        uint32_t freq = 240;
        int slp = 0;
        int txp = 78;
        if (sscanf(buf + 8, "%lu,%d,%d", &freq, &slp, &txp) == 3) {
          rtcProfile.magic = 0xCAFE1234;
          rtcProfile.cpuMhz = freq;
          rtcProfile.sleepEnabled = (slp != 0) ? 1 : 0;
          rtcProfile.txPower = (int8_t)txp;

          Serial.printf("\n>>> НОВЫЙ ПРОФИЛЬ: %lu MHz, Sleep=%d, Tx=%d — РЕСТАРТ <<<\n",
                        freq, slp, txp);
          udp.beginPacket(remIP, remPort);
          udp.write((uint8_t*)"ACK_CFG", 7);
          udp.endPacket();
          rebootRequested = true;
        }
      }
      else if (strcmp(buf, "CMD:CPUTEST") == 0) {
        lastCpuRes = runCpuAndChipTest();

        float curT = readInternalTempC();
        float deltaT = curT - rtcProfile.startTempC;
        char tempBuf[32];
        snprintf(tempBuf, sizeof(tempBuf), "|T=%.1f(dT=%+.1f)", curT, deltaT);

        String report = formatCpuTestReport(lastCpuRes) + String(tempBuf) + "|" + getSystemVersionsString();

        udp.beginPacket(remIP, remPort);
        udp.write((uint8_t*)report.c_str(), report.length());
        udp.endPacket();
      }
      else if (strcmp(buf, "CMD:MEMTEST") == 0) {
        lastMemRes = runFullMemoryTest();
        String report = formatMemTestReport(lastMemRes);

        udp.beginPacket(remIP, remPort);
        udp.write((uint8_t*)report.c_str(), report.length());
        udp.endPacket();
      }
      else if (strcmp(buf, "CMD:REBOOT") == 0) {
        Serial.println("\n>>> КОМАНДА CMD:REBOOT — ГОРЯЧИЙ РЕСТАРТ <<<");
        udp.beginPacket(remIP, remPort);
        udp.write((uint8_t*)"ACK_REBOOT", 10);
        udp.endPacket();
        rebootRequested = true;
      }
      else if (strncmp(buf, "RESULT:", 7) == 0) {
        if (strcmp(buf, "RESULT:PASS") == 0 && !brownoutDetected && lastMemRes.ok && lastCpuRes.ok) {
          testPassed = true;
        } else {
          testPassed = false;
        }
        udp.beginPacket(remIP, remPort);
        udp.write((uint8_t*)"ACK", 3);
        udp.endPacket();
      }
      else {
        udp.beginPacket(remIP, remPort);
        udp.write((uint8_t*)buf, len);
        udp.endPacket();
        udpEchoCount++;
      }
    }
  }

  if (rebootRequested) {
    delay(200);
    WiFi.softAPdisconnect(true);
    delay(100);
    ESP.restart();
  }

  static uint32_t lastBlink = 0;
  uint32_t blinkInterval = testPassed ? 1000 : 150;
  if (millis() - lastBlink >= blinkInterval) {
    lastBlink = millis();
    digitalWrite(LED_PIN, !digitalRead(LED_PIN));
  }

  static uint32_t lastReport = 0;
  if (millis() - lastReport > 5000) {
    lastReport = millis();
    Serial.printf("[DUT] %luMHz/%s/Tx%d | %s | CPU:%s MEM:%s | Echo:%lu | T=%.1f\n",
                  rtcProfile.cpuMhz, rtcProfile.sleepEnabled ? "SlpON" : "SlpOFF", rtcProfile.txPower,
                  testPassed ? "PASS" : "WAIT/FAIL",
                  lastCpuRes.ok ? "OK" : "FAIL",
                  lastMemRes.ok ? "OK" : "FAIL",
                  udpEchoCount,
                  readInternalTempC());
  }

}
