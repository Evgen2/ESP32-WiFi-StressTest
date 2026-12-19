/**
 * @file main.cpp
 * @brief Continuous Two-Stage Bench Tester firmware for ESP32-WiFi-StressTest.
 *
 * Stage 1: 3-minute warm-up at 240 MHz / Max TX + automated hot-reboot + verification.
 * Stage 2: Continuous looped matrix profiling across 6 CPU/Sleep/TxPower presets.
 *
 * Diagnostic methodology and test suite co-developed with Google Gemini (AI assistant).
 * Repository: https://github.com/Evgen2/ESP32-WiFi-StressTest
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include "bench_stats.h"

const char* TARGET_SSID = "ESP_RF_TEST";
const char* TARGET_PASS = "12345678";
const uint16_t UDP_PORT = 4210;
const int LED_PIN = 2;

const char* wifiStatusToStr(wl_status_t st) {
  switch (st) {
    case WL_IDLE_STATUS:     return "IDLE";
    case WL_NO_SSID_AVAIL:   return "NO_SSID (точка не видна)";
    case WL_SCAN_COMPLETED:  return "SCAN_DONE";
    case WL_CONNECTED:       return "CONNECTED (ожидание DHCP)";
    case WL_CONNECT_FAILED:  return "CONNECT_FAILED (срыв WPA2)";
    case WL_CONNECTION_LOST: return "CONNECTION_LOST";
    case WL_DISCONNECTED:    return "DISCONNECTED (таймаут)";
    default:                 return "UNKNOWN";
  }
}

WiFiUDP udp;
DutStats stats;
uint32_t lastParsedCpuIdx = 0;

// В tester/src/main.cpp:
bool dutBusyByOther = false;
String dutOwnerMac = "";

String sendCommandWithReply(IPAddress serverIP, const char* cmdMsg, uint32_t timeoutMs = 400) {
  dutBusyByOther = false;
  udp.begin(UDP_PORT);
  for (int attempt = 0; attempt < 4; attempt++) {
    udp.beginPacket(serverIP, UDP_PORT);
    udp.write((uint8_t*)cmdMsg, strlen(cmdMsg));
    udp.endPacket();

    uint32_t tWait = millis();
    while (millis() - tWait < timeoutMs) {
      int pktSize = udp.parsePacket();
      if (pktSize > 0) {
        char reply[160];
        int len = udp.read(reply, sizeof(reply) - 1);
        udp.stop();
        if (len > 0) {
          reply[len] = '\0';
          String res(reply);
          if (res.startsWith("BUSY:")) {
            dutBusyByOther = true;
            dutOwnerMac = res.substring(5);
            Serial.printf("\n[BUSY] ОТКАЗ ОТ DUT! Стенд уже занят другим тестером (MAC владельца: %s)\n",
                          dutOwnerMac.c_str());
          }
          return res;
        }
        return String("OK");
      }
      delay(5);
    }
  }
  udp.stop();
  return String("");
}

void blinkLed(uint32_t durationMs, uint32_t intervalMs) {
  uint32_t start = millis();
  while (millis() - start < durationMs) {
    digitalWrite(LED_PIN, !digitalRead(LED_PIN));
    delay(intervalMs);
  }
}

bool connectWithRetry(uint32_t& outDurationMs, int cycleNum = 0) {
  for (int attempt = 1; attempt <= 2; attempt++) {
    WiFi.disconnect(false, false);
    delay(700);

    uint32_t tStart = millis();
    WiFi.begin(TARGET_SSID, TARGET_PASS);

    while (millis() - tStart < 6000) {
      if (WiFi.status() == WL_CONNECTED && (uint32_t)WiFi.localIP() != 0) {
        outDurationMs = millis() - tStart;
        return true;
      }
      delay(20);
    }
    outDurationMs = millis() - tStart;

    if (cycleNum > 0) {
      Serial.printf("  [Цикл %d/%d | Попытка %d/2] Срыв за %lu мс -> Статус: %s (%d)\n",
                    cycleNum, CYCLES_PER_BATCH, attempt, outDurationMs,
                    wifiStatusToStr(WiFi.status()), WiFi.status());
    }
  }
  return false;
}

uint32_t parseCpuIndex(const String& cpuReport) {
  int pos = cpuReport.indexOf("IDX=");
  if (pos >= 0) {
    return (uint32_t)cpuReport.substring(pos + 4).toInt();
  }
  return 0;
}

// Возвращаем bool — подтвердил ли DUT смену профиля ответом "ACK_CFG"
bool applyPresetToDut(IPAddress gw, int presetIdx) {
  char cmd[40];
  snprintf(cmd, sizeof(cmd), "CMD:CFG:%lu,%u,%d",
           TEST_PRESETS[presetIdx].cpuMhz,
           TEST_PRESETS[presetIdx].sleepEn,
           TEST_PRESETS[presetIdx].txPower);
  String reply = sendCommandWithReply(gw, cmd, 500);
  return (reply == "ACK_CFG");
}

void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  Serial.begin(115200);
  delay(1000);

  Serial.println("\n==========================================");
  Serial.printf ("  TWO-STAGE ESP32 RF BENCH TESTER v%s   \n", TESTER_FW_VERSION);
  Serial.println("==========================================");

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  delay(3000);
}

void loop() {
  int batchSuccess = 0;
  uint32_t batchConnectMs = 0;
  int batchPacketsSent = 0;
  int batchPacketsReceived = 0;
  int32_t batchRssiSum = 0;
  bool batchHwOk = true;
  IPAddress lastServerIP;

  for (int cycle = 1; cycle <= CYCLES_PER_BATCH; cycle++) {
    digitalWrite(LED_PIN, HIGH);
    uint32_t connectDuration = 0;
    bool connected = connectWithRetry(connectDuration, cycle);
    digitalWrite(LED_PIN, LOW);

    if (!connected) {
      stats.recordCycleFail();
      if (stats.stage == 1) {
        Serial.printf("[%d/%d] [FAIL] Подключение/DHCP не удалось! Последний статус: %s\n",
                      cycle, CYCLES_PER_BATCH, wifiStatusToStr(WiFi.status()));
      }
      continue;
    }

    uint8_t* currentBssid = WiFi.BSSID();
    if (currentBssid != nullptr) {
      if (!stats.hasBssid || memcmp(stats.bssid, currentBssid, 6) != 0) {
        delay(100);
        IPAddress gw = WiFi.gatewayIP();

        Serial.printf("\n>>> ОБНАРУЖЕН НОВЫЙ DUT [MAC: %02X:%02X:%02X:%02X:%02X:%02X] — СБРОС НА 240 МГц <<<\n",
                      currentBssid[0], currentBssid[1], currentBssid[2],
                      currentBssid[3], currentBssid[4], currentBssid[5]);

        if (applyPresetToDut(gw, 0)) {
          stats.reset(currentBssid);
          Serial.printf("[OK] DUT подтвердил профиль 240 МГц / Max TX. Старт Этапа 1 (%lu сек)...\n",
                        WARMUP_DURATION_MS / 1000);
          WiFi.disconnect(false, false);
          delay(2500);
        } else {
          if (dutBusyByOther) {
            Serial.printf("[DIAG] Отключите второй тестер (%s) или подождите 60 сек освобождения DUT!\n",
                          dutOwnerMac.c_str());
            WiFi.disconnect(false, false);
            blinkLed(5000, 150);
          } else {
            Serial.println("[WARN] Нет ответа ACK_CFG от DUT при сбросе профиля! Повтор...");
            WiFi.disconnect(false, false);
            delay(500);
          }
        }
        return;
      }
    }

    WiFi.setSleep(false);
    int8_t rssi = WiFi.RSSI();
    lastServerIP = WiFi.gatewayIP();

    if (cycle == 1) {
      String cpuReply = sendCommandWithReply(lastServerIP, "CMD:CPUTEST", 500);

    if (dutBusyByOther) {
        Serial.printf("[DIAG] Тест прерван: другой тестер (%s) перехватил DUT! Ожидание 5 сек...\n",
                      dutOwnerMac.c_str());
        WiFi.disconnect(false, false);
        blinkLed(5000, 150);
        return;
      }      
      if (cpuReply.length() > 0) {
        stats.lastCpuReport = cpuReply;
        lastParsedCpuIdx = parseCpuIndex(cpuReply);
        if (cpuReply.startsWith("CPU:FAIL")) batchHwOk = false;
      }

      String memReply = sendCommandWithReply(lastServerIP, "CMD:MEMTEST", 500);
      if (memReply.length() > 0) {
        stats.lastMemReport = memReply;
        if (memReply.startsWith("MEM:FAIL")) batchHwOk = false;
      }
    }

    batchSuccess++;
    batchConnectMs += connectDuration;
    batchRssiSum += rssi;
    stats.recordCycleOk(connectDuration, rssi);

    udp.begin(UDP_PORT);
    int rxCount = 0;

    for (int p = 0; p < PACKETS_PER_CYCLE; p++) {
      batchPacketsSent++;
      if (stats.stage == 1) stats.packetsSent++;

      char msg[24];
      snprintf(msg, sizeof(msg), "PING_%d_%d", cycle, p);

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
            if (stats.stage == 1) stats.packetsReceived++;
          }
          break;
        }
        delay(1);
      }
      delay(5);
    }
    udp.stop();

    if (stats.stage == 1) {
      Serial.printf("[%d/%d] [OK] IP за %4lu мс | RSSI: %d dBm | UDP: %d/%d\n",
                    cycle, CYCLES_PER_BATCH, connectDuration, rssi, rxCount, PACKETS_PER_CYCLE);
    }
  }

  if (batchSuccess == 0) {
    if (stats.stage == 1) {
      Serial.println("DUT не отвечает / перезагружается. Ожидание...");
    }
    WiFi.disconnect(false, false);
    blinkLed(2000, 1000);
    return;
  }

  if (stats.stage == 1) {
    stats.processBatchStage1(batchSuccess, batchConnectMs, batchPacketsSent, batchPacketsReceived, batchRssiSum, batchHwOk);

    uint32_t dummyDur = 0;
    if (connectWithRetry(dummyDur)) {
      IPAddress gw = WiFi.gatewayIP();
      sendCommandWithReply(gw, stats.stage1Pass ? "RESULT:PASS" : "RESULT:FAIL", 250);

      if (stats.stage == 2) {
        applyPresetToDut(gw, 0);
        WiFi.disconnect(false, false);
        delay(2500);
        return;
      }

      if (!stats.rebootCommandSent && (millis() - stats.firstSeenMs >= WARMUP_DURATION_MS)) {
        Serial.println(">>> ОТПРАВКА КОМАНДЫ CMD:REBOOT НА DUT ДЛЯ ГОРЯЧЕЙ КАЛИБРОВКИ <<<");
        if (sendCommandWithReply(gw, "CMD:REBOOT", 300).length() > 0) {
          stats.rebootCommandSent = true;
          WiFi.disconnect(false, false);
          delay(2500);
          return;
        }
      }
    }
    WiFi.disconnect(false, false);

    if (stats.stage1Pass) {
      digitalWrite(LED_PIN, HIGH);
      delay(2000);
    } else {
      blinkLed(2000, 150);
    }
  }
  else if (stats.stage == 2) {
    bool presetDone = stats.processBatchStage2(batchSuccess, batchConnectMs, batchPacketsSent, batchPacketsReceived, batchHwOk, lastParsedCpuIdx);

    if (presetDone) {
      uint32_t dummyDur = 0;
      if (connectWithRetry(dummyDur)) {
        IPAddress gw = WiFi.gatewayIP();
        int nextIdx = stats.currentPresetIdx + 1;

        if (nextIdx < PRESET_COUNT) {
          stats.startPreset(nextIdx);
          applyPresetToDut(gw, nextIdx);
          WiFi.disconnect(false, false);
          delay(2500);
          return;
        } else {
          // Круг из 6 пресетов завершён: выводим накопительную таблицу и начинаем следующий круг
          stats.printFinalMatrixTable();
          stats.matrixRound++;
          stats.startPreset(0);
          applyPresetToDut(gw, 0);
          WiFi.disconnect(false, false);
          delay(2500);
          return;
        }
      }
      WiFi.disconnect(false, false);
    }
  }

  delay(1);
}
