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
#include <esp_wifi.h>
#include <esp32-hal-cpu.h>
#include "mem_test.h"
#include "cpu_test.h"

#ifdef __cplusplus
extern "C" {
#endif
  uint8_t temprature_sens_read();
#ifdef __cplusplus
}
#endif

float readInternalTempC() {
  return (temprature_sens_read() - 32) / 1.8f;
}

const char* AP_SSID = "ESP_RF_TEST";
const char* AP_PASS = "12345678";
const uint16_t UDP_PORT = 4210;
const int LED_PIN = 2;
const uint32_t OWNER_IDLE_RELEASE_MS = 30000; // Освобождать DUT, если владелец не выходил на связь 30 сек

// Профиль теста сохраняется в RTC-памяти при программном рестарте (CMD:CFG / CMD:REBOOT)
struct RtcTestProfile {
  uint32_t magic;
  uint32_t cpuMhz;
  uint8_t sleepEnabled; // 0 = false (WIFI_PS_NONE), 1 = true (WIFI_PS_MIN_MODEM)
  int8_t txPower;       // в единицах 0.25 dBm: 78 = 19.5dBm, 44 = 11dBm
  float startTempC;     // Базовая температура при холодном старте
  uint8_t ownerMac[6];  // MAC-адрес активного тестера
  bool hasOwner;        // Флаг захвата стенда активным тестером
};

RTC_NOINIT_ATTR RtcTestProfile rtcProfile;

WiFiUDP udp;
volatile uint32_t disconnectCount = 0;
uint32_t udpEchoCount = 0;
uint32_t lastOwnerActivityMs = 0;
bool brownoutDetected = false;
bool testPassed = false;
bool rebootRequested = false;

MemTestResult lastMemRes;
CpuTestResult lastCpuRes;

void initRtcProfile() {
  esp_reset_reason_t reason = esp_reset_reason();
  bool validFreq = (rtcProfile.cpuMhz == 240 || rtcProfile.cpuMhz == 160 || rtcProfile.cpuMhz == 80);

  // Полный сброс профиля и владельца только при подаче питания, кнопке Reset или невалидной RTC-памяти
  if (rtcProfile.magic != 0xCAFE1234 || !validFreq || reason == ESP_RST_POWERON || reason == ESP_RST_EXT) {
    rtcProfile.magic = 0xCAFE1234;
    rtcProfile.cpuMhz = 240;
    rtcProfile.sleepEnabled = 0;
    rtcProfile.txPower = WIFI_POWER_19_5dBm; // 78
    rtcProfile.startTempC = readInternalTempC();
    memset(rtcProfile.ownerMac, 0, 6);
    rtcProfile.hasOwner = false;
  }
}

void onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_AP_STACONNECTED) {
    const uint8_t* mac = info.wifi_ap_staconnected.mac;

    // Если подключился текущий владелец — обновляем таймер активности
    if (rtcProfile.hasOwner && memcmp(rtcProfile.ownerMac, mac, 6) == 0) {
      lastOwnerActivityMs = millis();
      return;
    }

    // Захват разрешён, только если владельца нет ИЛИ он не выходил на связь > 30 сек
    // (сразу после ESP.restart() millis() < 30000, поэтому чужой тестер перехватить сессию не сможет)
    if (!rtcProfile.hasOwner || (millis() - lastOwnerActivityMs > OWNER_IDLE_RELEASE_MS)) {
      memcpy(rtcProfile.ownerMac, mac, 6);
      rtcProfile.hasOwner = true;
      lastOwnerActivityMs = millis();
      Serial.printf("[LOCK] Активный тестер закреплён: %02X:%02X:%02X:%02X:%02X:%02X\n",
                    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
      Serial.printf("[BLOCK] Чужой тестер %02X:%02X:%02X:%02X:%02X:%02X заблокирован (владелец: %02X:%02X:%02X:%02X:%02X:%02X)\n",
                    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                    rtcProfile.ownerMac[0], rtcProfile.ownerMac[1], rtcProfile.ownerMac[2],
                    rtcProfile.ownerMac[3], rtcProfile.ownerMac[4], rtcProfile.ownerMac[5]);
    }
  } else if (event == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED) {
    disconnectCount = disconnectCount + 1;
  }
}

// Проверяет, есть ли среди подключённых станций чужой MAC (не владелец)
bool isForeignStationConnected(uint8_t* outForeignMac) {
  wifi_sta_list_t staList;
  if (esp_wifi_ap_get_sta_list(&staList) != ESP_OK) return false;

  for (int i = 0; i < staList.num; i++) {
    const uint8_t* staMac = staList.sta[i].mac;
    if (!rtcProfile.hasOwner || (millis() - lastOwnerActivityMs > OWNER_IDLE_RELEASE_MS)) {
      memcpy(rtcProfile.ownerMac, staMac, 6);
      rtcProfile.hasOwner = true;
      lastOwnerActivityMs = millis();
    } else if (memcmp(rtcProfile.ownerMac, staMac, 6) != 0) {
      if (outForeignMac) memcpy(outForeignMac, staMac, 6);
      return true;
    }
  }
  return false;
}

void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  Serial.begin(115200);
  delay(400);

  initRtcProfile();
  lastOwnerActivityMs = millis();

  // Устанавливаем частоту CPU из профиля строго ДО инициализации Wi-Fi
  setCpuFrequencyMhz(rtcProfile.cpuMhz);

  Serial.printf("\n=== DUT START | CPU: %lu MHz | Sleep: %s | TargetTx: %d ===\n",
                rtcProfile.cpuMhz,
                rtcProfile.sleepEnabled ? "ON" : "OFF",
                rtcProfile.txPower);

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

  WiFi.onEvent(onWiFiEvent);
  WiFi.mode(WIFI_AP);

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

  udp.begin(UDP_PORT);
  Serial.printf("[OK] SoftAP '%s' готова. IP: %s | ActualTx: %d\n",
                AP_SSID, WiFi.softAPIP().toString().c_str(), WiFi.getTxPower());
}

void loop() {
  int packetSize = udp.parsePacket();
  if (packetSize > 0) {
    char buf[80];
    int len = udp.read(buf, sizeof(buf) - 1);
    if (len > 0) {
      buf[len] = '\0';
      IPAddress remIP = udp.remoteIP();
      uint16_t remPort = udp.remotePort();

      // Если к точке доступа подключён посторонний тестер — отклоняем пакет и шлём отлуп
      uint8_t foreignMac[6];
      if (isForeignStationConnected(foreignMac)) {
        char busyMsg[48];
        snprintf(busyMsg, sizeof(busyMsg), "BUSY:%02X:%02X:%02X:%02X:%02X:%02X",
                 rtcProfile.ownerMac[0], rtcProfile.ownerMac[1], rtcProfile.ownerMac[2],
                 rtcProfile.ownerMac[3], rtcProfile.ownerMac[4], rtcProfile.ownerMac[5]);
        udp.beginPacket(remIP, remPort);
        udp.write((uint8_t*)busyMsg, strlen(busyMsg));
        udp.endPacket();

        Serial.printf("[REJECT] Пакет '%s' отклонён (чужой MAC %02X:%02X:%02X:%02X:%02X:%02X)\n",
                      buf, foreignMac[0], foreignMac[1], foreignMac[2],
                      foreignMac[3], foreignMac[4], foreignMac[5]);
        return;
      }

      lastOwnerActivityMs = millis();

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

        String report = formatCpuTestReport(lastCpuRes) + String(tempBuf);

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

