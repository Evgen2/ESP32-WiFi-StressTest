/**
 * @file main.cpp
 * @brief Continuous Bench Tester firmware for ESP32-WiFi-StressTest.
 *
 * Runs continuous cold WPA2 + DHCP connection cycles and UDP packet-loss bursts
 * against the DUT, tracks cumulative statistics per DUT MAC address (BSSID),
 * and reports PASS/FAIL status via Serial, LED, and UDP feedback.
 *
 * Diagnostic methodology and test suite co-developed with Google Gemini (AI assistant).
 * Repository: https://github.com/Evgen2/ESP32-WiFi-StressTest
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>

const char* TARGET_SSID = "ESP_RF_TEST";
const char* TARGET_PASS = "12345678";
const uint16_t UDP_PORT = 4210;
const int LED_PIN = 2;

const int CYCLES_PER_BATCH = 5;
const int PACKETS_PER_CYCLE = 50;

WiFiUDP udp;

// Накопительная статистика для текущего DUT (сбрасывается при смене BSSID)
struct DutStats {
  uint8_t bssid[6] = {0};
  bool hasBssid = false;
  uint32_t batchesTotal = 0;
  uint32_t batchesPassed = 0;
  uint32_t cyclesTotal = 0;
  uint32_t cyclesSuccess = 0;
  uint32_t packetsSent = 0;
  uint32_t packetsReceived = 0;
  uint32_t dhcpTimeSum = 0;
  uint32_t dhcpTimeMin = UINT32_MAX;
  uint32_t dhcpTimeMax = 0;
  int64_t rssiSum = 0;

  void reset(const uint8_t* newBssid) {
    memcpy(bssid, newBssid, 6);
    hasBssid = true;
    batchesTotal = 0;
    batchesPassed = 0;
    cyclesTotal = 0;
    cyclesSuccess = 0;
    packetsSent = 0;
    packetsReceived = 0;
    dhcpTimeSum = 0;
    dhcpTimeMin = UINT32_MAX;
    dhcpTimeMax = 0;
    rssiSum = 0;
  }
} stats;

void sendResultToDut(IPAddress serverIP, const char* resultMsg) {
  udp.begin(UDP_PORT);
  for (int attempt = 0; attempt < 5; attempt++) {
    udp.beginPacket(serverIP, UDP_PORT);
    udp.write((uint8_t*)resultMsg, strlen(resultMsg));
    udp.endPacket();

    uint32_t tWait = millis();
    while (millis() - tWait < 200) {
      if (udp.parsePacket() > 0) {
        udp.stop();
        return;
      }
      delay(5);
    }
  }
  udp.stop();
}

void blinkLed(uint32_t durationMs, uint32_t intervalMs) {
  uint32_t start = millis();
  while (millis() - start < durationMs) {
    digitalWrite(LED_PIN, !digitalRead(LED_PIN));
    delay(intervalMs);
  }
}

void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  Serial.begin(115200);
  delay(1000);

  Serial.println("\n==========================================");
  Serial.println("  CONTINUOUS ESP32 RF BENCH TESTER READY  ");
  Serial.println("==========================================");

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
}

void loop() {
  int batchSuccess = 0;
  uint32_t batchConnectMs = 0;
  int batchPacketsSent = 0;
  int batchPacketsReceived = 0;
  int32_t batchRssiSum = 0;
  IPAddress lastServerIP;

  for (int cycle = 1; cycle <= CYCLES_PER_BATCH; cycle++) {
    digitalWrite(LED_PIN, HIGH);
    WiFi.disconnect(true, true);
    delay(250);
    digitalWrite(LED_PIN, LOW);

    uint32_t tStart = millis();
    WiFi.begin(TARGET_SSID, TARGET_PASS);

    bool connected = false;
    while (millis() - tStart < 5000) {
      if (WiFi.status() == WL_CONNECTED && (uint32_t)WiFi.localIP() != 0) {
        connected = true;
        break;
      }
      delay(20);
    }

    uint32_t connectDuration = millis() - tStart;

    if (!connected) {
      if (stats.hasBssid) stats.cyclesTotal++;
      Serial.printf("[%d/%d] [FAIL] Срыв подключения/DHCP! Статус: %d (%lu мс)\n",
                    cycle, CYCLES_PER_BATCH, WiFi.status(), connectDuration);
      continue;
    }

    // Проверяем MAC-адрес (BSSID) подключённого DUT
    uint8_t* currentBssid = WiFi.BSSID();
    if (currentBssid != nullptr) {
      if (!stats.hasBssid || memcmp(stats.bssid, currentBssid, 6) != 0) {
        stats.reset(currentBssid);
        Serial.printf("\n>>> ОБНАРУЖЕН НОВЫЙ DUT [MAC: %02X:%02X:%02X:%02X:%02X:%02X] — СТАТИСТИКА СБРОШЕНА <<<\n",
                      currentBssid[0], currentBssid[1], currentBssid[2],
                      currentBssid[3], currentBssid[4], currentBssid[5]);
      }
    }

    WiFi.setSleep(false);
    int8_t rssi = WiFi.RSSI();
    lastServerIP = WiFi.gatewayIP();

    // Обновляем статистику серии и общую статистику DUT
    batchSuccess++;
    batchConnectMs += connectDuration;
    batchRssiSum += rssi;

    stats.cyclesTotal++;
    stats.cyclesSuccess++;
    stats.dhcpTimeSum += connectDuration;
    if (connectDuration < stats.dhcpTimeMin) stats.dhcpTimeMin = connectDuration;
    if (connectDuration > stats.dhcpTimeMax) stats.dhcpTimeMax = connectDuration;
    stats.rssiSum += rssi;

    udp.begin(UDP_PORT);
    int rxCount = 0;

    for (int p = 0; p < PACKETS_PER_CYCLE; p++) {
      batchPacketsSent++;
      stats.packetsSent++;

      char msg[24];
      snprintf(msg, sizeof(msg), "PING_%lu_%d_%d", stats.batchesTotal + 1, cycle, p);

      udp.beginPacket(lastServerIP, UDP_PORT);
      udp.write((uint8_t*)msg, strlen(msg));
      udp.endPacket();

      uint32_t tPing = millis();
      while (millis() - tPing < 80) {
        if (udp.parsePacket() > 0) {
          char reply[32];
          if (udp.read(reply, sizeof(reply) - 1) > 0) {
            rxCount++;
            batchPacketsReceived++;
            stats.packetsReceived++;
          }
          break;
        }
        delay(1);
      }
      delay(5);
    }
    udp.stop();

    Serial.printf("[%d/%d] [OK] IP за %4lu мс | RSSI: %d dBm | UDP: %d/%d\n",
                  cycle, CYCLES_PER_BATCH, connectDuration, rssi, rxCount, PACKETS_PER_CYCLE);
  }

  // Если ни одного подключения не было (DUT выключен или в ресете)
  if (batchSuccess == 0) {
    Serial.println("DUT не отвечает / не найден в эфире. Ожидание...");
    WiFi.disconnect(true, true);
    blinkLed(2000, 1000);
    return;
  }

  stats.batchesTotal++;

  float batchLoss = batchPacketsSent > 0
                      ? 100.0f * (batchPacketsSent - batchPacketsReceived) / batchPacketsSent
                      : 100.0f;
  uint32_t batchAvgDhcp = batchConnectMs / batchSuccess;
  int batchAvgRssi = batchRssiSum / batchSuccess;

  bool batchPass = (batchSuccess == CYCLES_PER_BATCH &&
                    batchAvgDhcp < 2500 &&
                    batchLoss <= 2.0f &&
                    batchAvgRssi > -75);

  if (batchPass) stats.batchesPassed++;

  // Расчёт общей статистики по текущему DUT
  float totalLoss = stats.packetsSent > 0
                      ? 100.0f * (stats.packetsSent - stats.packetsReceived) / stats.packetsSent
                      : 0.0f;
  uint32_t totalAvgDhcp = stats.cyclesSuccess > 0 ? stats.dhcpTimeSum / stats.cyclesSuccess : 0;
  int totalAvgRssi = stats.cyclesSuccess > 0 ? stats.rssiSum / stats.cyclesSuccess : 0;

  Serial.println("==========================================");
  Serial.printf("СЕРИЯ #%lu: %s | Conn %d/%d | DHCP: %lu мс | Loss: %.1f%% | RSSI: %d dBm\n",
                stats.batchesTotal, batchPass ? "[ PASS ]" : "[ FAIL ]",
                batchSuccess, CYCLES_PER_BATCH, batchAvgDhcp, batchLoss, batchAvgRssi);
  Serial.printf("ИТОГО ПО DUT [%02X:%02X:%02X:%02X:%02X:%02X]:\n",
                stats.bssid[0], stats.bssid[1], stats.bssid[2],
                stats.bssid[3], stats.bssid[4], stats.bssid[5]);
  Serial.printf("  Серии PASS:   %lu / %lu\n", stats.batchesPassed, stats.batchesTotal);
  Serial.printf("  Циклы OK:     %lu / %lu\n", stats.cyclesSuccess, stats.cyclesTotal);
  Serial.printf("  DHCP (м/с/м): %lu / %lu / %lu мс\n", stats.dhcpTimeMin, totalAvgDhcp, stats.dhcpTimeMax);
  Serial.printf("  Общие потери: %.2f%% (%lu/%lu) | Ср. RSSI: %d dBm\n",
                totalLoss, stats.packetsSent - stats.packetsReceived, stats.packetsSent, totalAvgRssi);
  Serial.println("==========================================");

  // Отправка вердикта серии на DUT
  WiFi.disconnect(true, true);
  delay(200);
  WiFi.begin(TARGET_SSID, TARGET_PASS);
  uint32_t tConn = millis();
  while (millis() - tConn < 4000 && WiFi.status() != WL_CONNECTED) {
    delay(20);
  }
  if (WiFi.status() == WL_CONNECTED) {
    sendResultToDut(WiFi.gatewayIP(), batchPass ? "RESULT:PASS" : "RESULT:FAIL");
  }
  WiFi.disconnect(true, true);

  if (batchPass) {
    digitalWrite(LED_PIN, HIGH);
    delay(3000);
  } else {
    blinkLed(3000, 150);
  }
}
