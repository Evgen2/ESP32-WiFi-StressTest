/**
 * @file main.cpp
 * @brief Device Under Test (DUT) firmware for ESP32-WiFi-StressTest.
 *
 * Hosts a SoftAP at 240 MHz, WIFI_PS_NONE, and max TX power (19.5 dBm)
 * with a UDP echo server and brownout/disconnect diagnostics.
 *
 * Diagnostic methodology and test suite co-developed with Google Gemini (AI assistant).
 * Repository: hhttps://github.com/Evgen2/ESP32-WiFi-StressTest
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_wifi.h>
#include <esp32-hal-cpu.h>

const char* AP_SSID = "ESP_RF_TEST";
const char* AP_PASS = "12345678";
const uint16_t UDP_PORT = 4210;
const int LED_PIN = 2;

WiFiUDP udp;
volatile uint32_t disconnectCount = 0;
uint32_t udpEchoCount = 0;
bool brownoutDetected = false;
bool testPassed = false;

void onWiFiEvent(WiFiEvent_t event) {
  if (event == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED) {
    disconnectCount++;
  }
}

void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  Serial.begin(115200);
  delay(500);

  // Максимальная частота CPU для стресс-теста
  setCpuFrequencyMhz(240);
  Serial.printf("\n=== DUT SELF-TEST START (CPU: %ld MHz) ===\n", getCpuFrequencyMhz());

  if (esp_reset_reason() == ESP_RST_BROWNOUT) {
    brownoutDetected = true;
    Serial.println("[FAIL] Reset reason: BROWNOUT!");
  }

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
  // Выставляем режим без сна и максимальную мощность строго ПОСЛЕ softAP
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);

  udp.begin(UDP_PORT);
  Serial.printf("[OK] SoftAP '%s' запущена. IP: %s | TxPower: %d\n",
                AP_SSID, WiFi.softAPIP().toString().c_str(), WiFi.getTxPower());
  Serial.println("Ожидание Тестера-клиента (LED мигает быстро до получения PASS)...");
}

void loop() {
  int packetSize = udp.parsePacket();
  if (packetSize > 0) {
    char buf[64];
    int len = udp.read(buf, sizeof(buf) - 1);
    if (len > 0) {
      buf[len] = '\0';

      // Проверяем, не прислал ли тестер итоговый вердикт
      if (strncmp(buf, "RESULT:", 7) == 0) {
        if (strcmp(buf, "RESULT:PASS") == 0 && !brownoutDetected) {
          testPassed = true;
          Serial.println("\n>>> ОТ ТЕСТЕРА ПОЛУЧЕН ВЕРДИКТ: [ PASS ] <<<");
        } else {
          testPassed = false;
          Serial.println("\n>>> ОТ ТЕСТЕРА ПОЛУЧЕН ВЕРДИКТ: [ FAIL ] <<<");
        }
        // Отправляем подтверждение получения вердикта
        udp.beginPacket(udp.remoteIP(), udp.remotePort());
        udp.write((uint8_t*)"ACK", 3);
        udp.endPacket();
      } else {
        // Обычный эхо-ответ на пинг
        udp.beginPacket(udp.remoteIP(), udp.remotePort());
        udp.write((uint8_t*)buf, len);
        udp.endPacket();
        udpEchoCount++;
      }
    }
  }

  // Управление LED: медленно (1000 мс) если PASS, быстро (150 мс) если FAIL или нет ответа
  static uint32_t lastBlink = 0;
  uint32_t blinkInterval = testPassed ? 1000 : 150;
  if (millis() - lastBlink >= blinkInterval) {
    lastBlink = millis();
    digitalWrite(LED_PIN, !digitalRead(LED_PIN));
  }

  // Вывод статистики в Serial раз в 3 секунды
  static uint32_t lastReport = 0;
  if (millis() - lastReport > 3000) {
    lastReport = millis();
    Serial.printf("[DUT STAT] Status: %s | HeapMin: %lu | UDP Echo: %lu | Disconnects: %lu | Brownout: %s\n",
                  testPassed ? "PASS" : "WAIT/FAIL",
                  ESP.getMinFreeHeap(), udpEchoCount, disconnectCount,
                  brownoutDetected ? "YES" : "NO");
  }
}
