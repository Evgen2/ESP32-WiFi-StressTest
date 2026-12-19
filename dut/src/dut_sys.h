/* dut_sys.h */
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>

#define DUT_FW_VERSION "0.0.2"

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

extern RtcTestProfile rtcProfile;

void initRtcProfile();
float readInternalTempC();
String getSystemVersionsString();
void runBackgroundCore1Load();

bool tryLockOwnerMac(const uint8_t* mac);
bool checkAndLockSenderIp(IPAddress ip, char* outBusyMsg, size_t maxLen);

void startCore0StressLoad();
