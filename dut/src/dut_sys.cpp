/* dut_sys.cpp */
#include "dut_sys.h"
#include <esp_idf_version.h>
#include <esp_chip_info.h>
#include <lwip/etharp.h>
#include <lwip/ip4_addr.h>

#ifdef __cplusplus
extern "C" {
#endif
uint8_t temprature_sens_read();
#ifdef __cplusplus
}
#endif

static const uint32_t OWNER_IDLE_RELEASE_MS = 30000;
static uint32_t lastOwnerActivityMs = 0;

RTC_NOINIT_ATTR RtcTestProfile rtcProfile;

float readInternalTempC() {
  return (temprature_sens_read() - 32.0f) / 1.8f;
}

void initRtcProfile() {
  esp_reset_reason_t reason = esp_reset_reason();
  bool validFreq = (rtcProfile.cpuMhz == 240 || rtcProfile.cpuMhz == 160 || rtcProfile.cpuMhz == 80);

  if (rtcProfile.magic != 0xCAFE1234 || !validFreq || reason == ESP_RST_POWERON || reason == ESP_RST_EXT) {
    rtcProfile.magic = 0xCAFE1234;
    rtcProfile.cpuMhz = 240;
    rtcProfile.sleepEnabled = 0;
    rtcProfile.txPower = WIFI_POWER_19_5dBm;
    rtcProfile.startTempC = readInternalTempC();
    memset(rtcProfile.ownerMac, 0, 6);
    rtcProfile.hasOwner = false;
  }
  lastOwnerActivityMs = millis();
}
void runBackgroundCore1Load() {
  if (rtcProfile.cpuMhz != 240) return;

  static volatile uint32_t sink = 0;
  uint32_t acc = sink;
  for (int i = 0; i < 400; i++) {
    acc = (acc * 1664525UL + 1013904223UL) ^ (uint32_t)i;
  }
  sink = acc;
}

String getSystemVersionsString() {
  esp_chip_info_t chip_info;
  esp_chip_info(&chip_info);

  const char* model = "ESP32";
  switch (chip_info.model) {
    case CHIP_ESP32:   model = "ESP32"; break;
    case CHIP_ESP32S2: model = "ESP32-S2"; break;
    case CHIP_ESP32S3: model = "ESP32-S3"; break;
    case CHIP_ESP32C3: model = "ESP32-C3"; break;
    default:           model = "ESP32-UNK"; break;
  }

  #ifdef ESP_ARDUINO_VERSION_MAJOR
    int ardMaj = ESP_ARDUINO_VERSION_MAJOR;
    int ardMin = ESP_ARDUINO_VERSION_MINOR;
    int ardPat = ESP_ARDUINO_VERSION_PATCH;
  #else
    int ardMaj = 2, ardMin = 0, ardPat = 0;
  #endif

  #if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
    uint16_t fullRev = chip_info.revision;
  #else
    uint16_t fullRev = chip_info.full_revision;
  #endif

  char buf[160];
  snprintf(buf, sizeof(buf),
           "DUT=%s|CHIP=%s(rev%d,%dc)|ARD=%d.%d.%d|IDF=%s",
           DUT_FW_VERSION, model, fullRev, chip_info.cores,
           ardMaj, ardMin, ardPat, esp_get_idf_version());
  return String(buf);
}


bool tryLockOwnerMac(const uint8_t* mac) {
  if (rtcProfile.hasOwner && memcmp(rtcProfile.ownerMac, mac, 6) == 0) {
    lastOwnerActivityMs = millis();
    return true;
  }
  if (!rtcProfile.hasOwner || (millis() - lastOwnerActivityMs > OWNER_IDLE_RELEASE_MS)) {
    memcpy(rtcProfile.ownerMac, mac, 6);
    rtcProfile.hasOwner = true;
    lastOwnerActivityMs = millis();
    return true;
  }
  return false;
}

static bool getMacByIp(IPAddress ip, uint8_t* outMac) {
  ip4_addr_t targetIp;
  targetIp.addr = (uint32_t)ip;
  struct eth_addr* ethRet = nullptr;
  const ip4_addr_t* ipRet = nullptr;

  for (struct netif* netif = netif_list; netif != nullptr; netif = netif->next) {
    if (etharp_find_addr(netif, &targetIp, &ethRet, &ipRet) >= 0 && ethRet != nullptr) {
      memcpy(outMac, ethRet->addr, 6);
      return true;
    }
  }
  return false;
}

bool checkAndLockSenderIp(IPAddress ip, char* outBusyMsg, size_t maxLen) {
  uint8_t senderMac[6];
  if (getMacByIp(ip, senderMac)) {
    if (!tryLockOwnerMac(senderMac)) {
      snprintf(outBusyMsg, maxLen, "BUSY:%02X:%02X:%02X:%02X:%02X:%02X",
               rtcProfile.ownerMac[0], rtcProfile.ownerMac[1], rtcProfile.ownerMac[2],
               rtcProfile.ownerMac[3], rtcProfile.ownerMac[4], rtcProfile.ownerMac[5]);
      return false;
    }
  }
  lastOwnerActivityMs = millis();
  return true;
}

#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
void core0StressTask(void* param) {
  volatile uint32_t sink = 0;
  while (true) {
    if (rtcProfile.cpuMhz == 240) {
      uint32_t tEnd = micros() + 3500; // 3.5 мс непрерывной нагрузки на ядре 0
      uint32_t acc = sink;
      while (micros() < tEnd) {
        acc = (acc * 1664525UL + 1013904223UL) ^ acc;
      }
      sink = acc;
    }
    vTaskDelay(1); // 1 тик (1 мс) отдаём планировщику, чтобы не сработал WDT
  }
}
#endif

void startCore0StressLoad() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  xTaskCreatePinnedToCore(
    core0StressTask,
    "c0_stress",
    2048,
    nullptr,
    1,       // Низкий приоритет (ниже задач Wi-Fi и lwIP), чтобы не ломать тайминги драйвера
    nullptr,
    0        // Привязка строго к ядру 0 (Protocol CPU)
  );
  Serial.println("[SYS] Arduino 3.x detected: Core 0 dual-load stress task started");
#endif
}
