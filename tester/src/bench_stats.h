/* bench_stats.h */
#pragma once
#include <Arduino.h>

#define TESTER_FW_VERSION "0.0.2"

const int CYCLES_PER_BATCH = 5;
const int PACKETS_PER_CYCLE = 50;
const uint32_t WARMUP_DURATION_MS = 180000;     // 3 минуты прогрева на Этапе 1
const uint32_t POST_REBOOT_BATCHES = 3;       // Контрольные серии после горячего рестарта
const uint32_t MATRIX_BATCHES_PER_PRESET = 2; // По 2 серии (10 циклов) на профиль за один круг

struct TestPreset {
  const char* name;
  uint32_t cpuMhz;
  uint8_t sleepEn;
  int8_t txPower;
};

const int PRESET_COUNT = 6;
const TestPreset TEST_PRESETS[PRESET_COUNT] = {
  {"240MHz | Slp=OFF | Tx=Max", 240, 0, 78},
  {"240MHz | Slp=OFF | Tx=11d", 240, 0, 44},
  {"240MHz | Slp=ON  | Tx=Max", 240, 1, 78},
  {"160MHz | Slp=OFF | Tx=Max", 160, 0, 78},
  {"160MHz | Slp=OFF | Tx=11d", 160, 0, 44},
  {"80MHz  | Slp=ON  | Tx=11d",  80, 1, 78}
};

struct MatrixRow {
  uint32_t roundsCount = 0;
  uint32_t roundsPassed = 0;
  uint32_t cyclesOk = 0;
  uint32_t cyclesTotal = 0;
  uint64_t dhcpTimeSum = 0;
  uint32_t pktsSent = 0;
  uint32_t pktsRecv = 0;
  uint32_t lastCpuIdx = 0;
  char lastTempStr[20] = "N/A";
  char lastHwErr[24] = "OK";
};

struct DutVerdict {
  bool passed;
  int score;          // 0..100 баллов
  char grade;         // 'A', 'B', 'C' или 'F'
  const char* reason; // Причина брака или статус
};

struct DutStats {
  uint8_t bssid[6] = {0};
  bool hasBssid = false;
  uint32_t firstSeenMs = 0;

  uint8_t stage = 1; // 1 = Прогрев+Ребут (240МГц), 2 = Непрерывные круги матрицы
  bool rebootCommandSent = false;
  bool stage1Pass = false;
  bool hasHwFail = false;

  int stage1Score = 0;
  char stage1Grade = 'F';
  const char* stage1Reason = "IN PROGRESS";

  uint32_t postRebootBatches = 0;
  uint32_t postRebootPassed = 0;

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

  String lastMemReport = "N/A";
  String lastCpuReport = "N/A";

  uint32_t matrixRound = 1;
  int currentPresetIdx = 0;
  uint32_t presetBatches = 0;
  uint32_t presetCyclesOk = 0;
  uint32_t presetCyclesTotal = 0;
  uint32_t presetDhcpSum = 0;
  uint32_t presetPktsSent = 0;
  uint32_t presetPktsRecv = 0;
  MatrixRow matrixResults[PRESET_COUNT];

  void reset(const uint8_t* newBssid);
  void startPreset(int idx);
  void recordCycleOk(uint32_t dhcpMs, int8_t rssi);
  void recordCycleFail();
  DutVerdict calculateVerdict();
  void processBatchStage1(int batchSuccess, uint32_t batchConnectMs,
                          int batchPacketsSent, int batchPacketsReceived,
                          int32_t batchRssiSum, bool hwOk);
  bool processBatchStage2(int batchSuccess, uint32_t batchConnectMs,
                          int batchPacketsSent, int batchPacketsReceived,
                          bool hwOk, uint32_t parsedCpuIdx);
  void printFinalMatrixTable();
};
