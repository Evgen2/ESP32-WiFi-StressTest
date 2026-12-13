/**
 * @file main.cpp
 * @brief Continuous Bench Tester firmware for ESP32-WiFi-StressTest.
 *
 * Runs continuous cold WPA2 + DHCP connection cycles and UDP packet-loss bursts
 * against the DUT, reporting PASS/FAIL status via Serial, LED, and UDP feedback.
 *
 * Diagnostic methodology and test suite co-developed with Google Gemini (AI assistant).
 * Repository: hhttps://github.com/Evgen2/ESP32-WiFi-StressTest
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>

const char* TARGET_SSID = "ESP_RF_TEST";
const char* TARGET_PASS = "12345678";
const uint16_t UDP_PORT = 4210;
const int LED_PIN = 2;

const int CYCLES_PER_BATCH = 5;   // Циклов в одной серии (занимает ~6-8 сек)
const int PACKETS_PER_CYCLE = 50; // Пакетов в каждом цикле

WiFiUDP udp;
uint32_t batchNumber = 0;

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
  batchNumber++;
  Serial.printf("\n================ СЕРИЯ #%lu ================\n", batchNumber);

  int successConnections = 0;
  uint32_t totalConnectMs = 0;
  int totalPacketsSent = 0;
  int totalPacketsReceived = 0;
  int32_t rssiSum = 0;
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
      Serial.printf("[%d/%d] [FAIL] Срыв подключения/DHCP! Статус: %d (%lu мс)\n",
                    cycle, CYCLES_PER_BATCH, WiFi.status(), connectDuration);
      continue;
    }

    WiFi.setSleep(false);
    successConnections++;
    totalConnectMs += connectDuration;
    int8_t rssi = WiFi.RSSI();
    rssiSum += rssi;
    lastServerIP = WiFi.gatewayIP();

    udp.begin(UDP_PORT);
    int rxCount = 0;

    for (int p = 0; p < PACKETS_PER_CYCLE; p++) {
      totalPacketsSent++;
      char msg[24];
      snprintf(msg, sizeof(msg), "PING_%lu_%d_%d", batchNumber, cycle, p);

      udp.beginPacket(lastServerIP, UDP_PORT);
      udp.write((uint8_t*)msg, strlen(msg));
      udp.endPacket();

      uint32_t tPing = millis();
      while (millis() - tPing < 80) {
        if (udp.parsePacket() > 0) {
          char reply[32];
          if (udp.read(reply, sizeof(reply) - 1) > 0) {
            rxCount++;
            totalPacketsReceived++;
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

  // Если ни одного подключения не было (DUT выключен или перезагружается)
  if (successConnections == 0) {
    Serial.println("DUT не отвечает / не найден в эфире. Ожидание...");
    WiFi.disconnect(true, true);
    blinkLed(2000, 1000); // Редкое мигание в режиме ожидания
    return;
  }

  float lossPercent = totalPacketsSent > 0
                        ? 100.0f * (totalPacketsSent - totalPacketsReceived) / totalPacketsSent
                        : 100.0f;
  uint32_t avgConnectMs = totalConnectMs / successConnections;
  int avgRssi = rssiSum / successConnections;

  bool batchPass = (successConnections == CYCLES_PER_BATCH &&
                    avgConnectMs < 2500 &&
                    lossPercent <= 2.0f &&
                    avgRssi > -75);

  Serial.println("------------------------------------------");
  Serial.printf("Серия #%lu ИТОГ: Conn %d/%d | DHCP ср: %lu мс | Потери: %.1f%% | RSSI ср: %d dBm\n",
                batchNumber, successConnections, CYCLES_PER_BATCH, avgConnectMs, lossPercent, avgRssi);
  Serial.printf("ВЕРДИКТ СЕРИИ: %s\n", batchPass ? "[ PASS ]" : "[ FAIL ]");
  Serial.println("------------------------------------------");

  // Передаём вердикт текущей серии на DUT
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

  // Показываем результат серии светодиодом 3 секунды перед началом следующей серии
  if (batchPass) {
    digitalWrite(LED_PIN, HIGH); // Горит ровно 3 сек = PASS
    delay(10000);
  } else {
    blinkLed(10000, 150);         // Часто мигает 3 сек = FAIL
  }
}
