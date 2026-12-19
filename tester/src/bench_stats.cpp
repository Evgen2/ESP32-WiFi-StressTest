/* bench_stats.cpp */
#include "bench_stats.h"

static void extractHwError(const String& cpuRep, const String& memRep, char* outErr, size_t maxLen) {
  int pos = memRep.indexOf("ERR=");
  if (pos >= 0) {
    int endPos = memRep.indexOf('|', pos);
    String err = (endPos > pos) ? memRep.substring(pos + 4, endPos) : memRep.substring(pos + 4);
    if (err != "NONE" && err.length() > 0) {
      snprintf(outErr, maxLen, "%s", err.c_str());
      return;
    }
  }
  pos = cpuRep.indexOf("ERR=");
  if (pos >= 0) {
    int endPos = cpuRep.indexOf('|', pos);
    String err = (endPos > pos) ? cpuRep.substring(pos + 4, endPos) : cpuRep.substring(pos + 4);
    if (err != "NONE" && err.length() > 0) {
      snprintf(outErr, maxLen, "%s", err.c_str());
      return;
    }
  }
  snprintf(outErr, maxLen, "OK");
}

static void extractTempInfo(const String& cpuRep, char* outTemp, size_t maxLen) {
  int pos = cpuRep.indexOf("|T=");
  if (pos >= 0) {
    String tStr = cpuRep.substring(pos + 3);
    snprintf(outTemp, maxLen, "%s", tStr.c_str());
  } else {
    snprintf(outTemp, maxLen, "N/A");
  }
}

void DutStats::reset(const uint8_t* newBssid) {
  memcpy(bssid, newBssid, 6);
  hasBssid = true;
  firstSeenMs = millis();
  stage = 1;
  rebootCommandSent = false;
  stage1Pass = false;
  hasHwFail = false;
  stage1Score = 0;
  stage1Grade = 'F';
  stage1Reason = "IN PROGRESS";
  postRebootBatches = 0;
  postRebootPassed = 0;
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
  lastMemReport = "N/A";
  lastCpuReport = "N/A";
  matrixRound = 1;
  currentPresetIdx = 0;
  for (int i = 0; i < PRESET_COUNT; i++) {
    matrixResults[i] = MatrixRow();
  }
}

void DutStats::startPreset(int idx) {
  currentPresetIdx = idx;
  presetBatches = 0;
  presetCyclesOk = 0;
  presetCyclesTotal = 0;
  presetDhcpSum = 0;
  presetPktsSent = 0;
  presetPktsRecv = 0;
}

void DutStats::recordCycleOk(uint32_t dhcpMs, int8_t rssi) {
  if (stage == 1) {
    cyclesTotal++;
    cyclesSuccess++;
    dhcpTimeSum += dhcpMs;
    if (dhcpMs < dhcpTimeMin) dhcpTimeMin = dhcpMs;
    if (dhcpMs > dhcpTimeMax) dhcpTimeMax = dhcpMs;
    rssiSum += rssi;
  } else if (stage == 2) {
    presetCyclesTotal++;
    presetCyclesOk++;
    presetDhcpSum += dhcpMs;
  }
}

void DutStats::recordCycleFail() {
  if (!hasBssid) return;
  if (stage == 1) {
    cyclesTotal++;
  } else if (stage == 2) {
    presetCyclesTotal++;
  }
}

DutVerdict DutStats::calculateVerdict() {
  DutVerdict v = {true, 100, 'A', "OK"};

  float totalLoss = packetsSent > 0 ? (100.0f * (packetsSent - packetsReceived) / packetsSent) : 100.0f;
  float successRate = cyclesTotal > 0 ? (100.0f * cyclesSuccess / cyclesTotal) : 0.0f;
  float postRebootRate = postRebootBatches > 0 ? (100.0f * postRebootPassed / postRebootBatches) : 100.0f;
  uint32_t totalAvgDhcp = cyclesSuccess > 0 ? (dhcpTimeSum / cyclesSuccess) : 6000;

  // 1. Расчёт штрафов из 100 баллов (без привязки к RSSI, с допуском на эфирные помехи)
  // а) Потери UDP: до -50 баллов (10% потерь = -50 баллов)
  int penaltyLoss = min(50, (int)(totalLoss * 5.0f));

  // б) Среднее время WPA2 + DHCP: норма <= 1250 мс, каждые 80 мс сверх = -1 балл (до -25 баллов)
  int penaltyDhcp = (totalAvgDhcp > 1250) ? min(25, (int)((totalAvgDhcp - 1250) / 80)) : 0;

  // в) Разброс DHCP (джиттер Max - Min): допуск до 700 мс на помехи эфира, далее -1 балл за 150 мс (до -15 баллов)
  uint32_t dhcpJitter = (dhcpTimeMax >= dhcpTimeMin) ? (dhcpTimeMax - dhcpTimeMin) : 0;
  int penaltyJitter = (dhcpJitter > 700) ? min(15, (int)((dhcpJitter - 700) / 150)) : 0;

  // г) Срывы циклов (неудачные попытки подключения): -5 баллов за каждый срыв (до -10 баллов)
  uint32_t failedCycles = (cyclesTotal >= cyclesSuccess) ? (cyclesTotal - cyclesSuccess) : 0;
  int penaltyDrops = min(10, (int)(failedCycles * 5));

  v.score = max(0, 100 - penaltyLoss - penaltyDhcp - penaltyJitter - penaltyDrops);

  // 2. Жёсткие критерии отбраковки (перекрывают баллы, ограничивая максимум до 55)
  if (hasHwFail) {
    v.passed = false;
    v.score = 0;
    v.grade = 'F';
    v.reason = "CPU/MEM HW FAIL";
    return v;
  }
  if (postRebootRate < 65.0f) {
    v.passed = false;
    v.score = min(v.score, 35);
    v.grade = 'F';
    v.reason = "POST-REBOOT FAIL";
    return v;
  }
  if (totalLoss > 10.0f) {
    v.passed = false;
    v.score = min(v.score, 50);
    v.grade = 'F';
    v.reason = "UDP LOSS > 10%";
    return v;
  }
  if (successRate < 90.0f) {
    v.passed = false;
    v.score = min(v.score, 55);
    v.grade = 'F';
    v.reason = "CONN RATE < 90%";
    return v;
  }

  // 3. Присвоение грейда по итоговому баллу
  if (v.score >= 90) {
    v.grade = 'A';
  } else if (v.score >= 75) {
    v.grade = 'B';
  } else if (v.score >= 60) {
    v.grade = 'C';
  } else {
    v.passed = false;
    v.grade = 'F';
    v.reason = "LOW SCORE (<60)";
  }

  return v;
}

void DutStats::processBatchStage1(int batchSuccess, uint32_t batchConnectMs,
                                  int batchPacketsSent, int batchPacketsReceived,
                                  int32_t batchRssiSum, bool hwOk) {
  batchesTotal++;
  if (!hwOk) hasHwFail = true;

  float batchLoss = batchPacketsSent > 0
                      ? 100.0f * (batchPacketsSent - batchPacketsReceived) / batchPacketsSent
                      : 100.0f;
  uint32_t batchAvgDhcp = batchConnectMs / batchSuccess;
  int batchAvgRssi = batchRssiSum / batchSuccess;

  bool batchPass = (batchSuccess == CYCLES_PER_BATCH && batchAvgDhcp < 2500 && batchLoss <= 5.0f && hwOk);
  if (batchPass) batchesPassed++;

  if (rebootCommandSent) {
    postRebootBatches++;
    if (batchPass) postRebootPassed++;
  }

  float totalLoss = packetsSent > 0 ? 100.0f * (packetsSent - packetsReceived) / packetsSent : 0.0f;
  uint32_t totalAvgDhcp = cyclesSuccess > 0 ? dhcpTimeSum / cyclesSuccess : 0;
  uint32_t elapsedSec = (millis() - firstSeenMs) / 1000;

  DutVerdict verdict = calculateVerdict();
  stage1Pass = verdict.passed;
  stage1Score = verdict.score;
  stage1Grade = verdict.grade;
  stage1Reason = verdict.reason;

  Serial.println("==========================================");
  Serial.printf("[ЭТАП 1] СЕРИЯ #%lu (%s, всего %lu сек): %s | Conn %d/%d | DHCP: %lu мс | Loss: %.1f%% | RSSI: %d dBm\n",
                batchesTotal, rebootCommandSent ? "ПОСЛЕ РЕБУТА" : "ПРОГРЕВ", elapsedSec,
                batchPass ? "[ PASS ]" : "[ FAIL ]", batchSuccess, CYCLES_PER_BATCH, batchAvgDhcp, batchLoss, batchAvgRssi);
  Serial.printf("  %s\n  %s\n", lastCpuReport.c_str(), lastMemReport.c_str());
  Serial.printf("  ИТОГО ЭТАП 1: Серии %lu/%lu | Циклы %lu/%lu | DHCP %lu/%lu/%lu мс | Потери %.2f%% | Баллы: %d/100 [%c]\n",
                batchesPassed, batchesTotal, cyclesSuccess, cyclesTotal,
                dhcpTimeMin, totalAvgDhcp, dhcpTimeMax, totalLoss, stage1Score, stage1Grade);

  if (rebootCommandSent && postRebootBatches >= POST_REBOOT_BATCHES) {
    if (stage1Pass) {
      Serial.printf(">>> ИТОГ ЭТАПА 1 (240 МГц MAX): [ ГОДЕН / PASS ] — ОЦЕНКА: %d/100 [Grade %c] — ЗАПУСК МАТРИЦЫ <<<\n",
                    stage1Score, stage1Grade);
    } else {
      Serial.printf(">>> ИТОГ ЭТАПА 1 (240 МГц MAX): [ БРАК / FAIL ] — ОЦЕНКА: %d/100 (%s) — ЗАПУСК МАТРИЦЫ <<<\n",
                    stage1Score, stage1Reason);
    }
    stage = 2;
    matrixRound = 1;
    startPreset(0);
  }
  Serial.println("==========================================");
}

bool DutStats::processBatchStage2(int batchSuccess, uint32_t batchConnectMs,
                                  int batchPacketsSent, int batchPacketsReceived,
                                  bool hwOk, uint32_t parsedCpuIdx) {
  presetBatches++;
  presetPktsSent += batchPacketsSent;
  presetPktsRecv += batchPacketsReceived;
  if (!hwOk) hasHwFail = true;

  if (presetBatches < MATRIX_BATCHES_PER_PRESET) {
    return false;
  }

  MatrixRow& row = matrixResults[currentPresetIdx];
  row.roundsCount++;
  row.cyclesOk += presetCyclesOk;
  row.cyclesTotal += presetCyclesTotal;
  row.dhcpTimeSum += presetDhcpSum;
  row.pktsSent += presetPktsSent;
  row.pktsRecv += presetPktsRecv;
  row.lastCpuIdx = parsedCpuIdx;
  extractHwError(lastCpuReport, lastMemReport, row.lastHwErr, sizeof(row.lastHwErr));
  extractTempInfo(lastCpuReport, row.lastTempStr, sizeof(row.lastTempStr));

  uint32_t curAvgDhcp = presetCyclesOk > 0 ? (presetDhcpSum / presetCyclesOk) : 0;
  float curLoss = presetPktsSent > 0 ? (100.0f * (presetPktsSent - presetPktsRecv) / presetPktsSent) : 100.0f;
  float curRate = presetCyclesTotal > 0 ? (100.0f * presetCyclesOk / presetCyclesTotal) : 0.0f;
  bool roundPass = hwOk && (curRate >= 90.0f) && (curAvgDhcp < 2500) && (curLoss <= 10.0f);
  if (roundPass) row.roundsPassed++;

  Serial.printf("[КРУГ #%lu | %d/%d] %-25s -> %s | Conn: %lu/%lu | DHCP: %4lu мс | Loss: %4.1f%% | T: %s | HW: %s\n",
                matrixRound, currentPresetIdx + 1, PRESET_COUNT,
                TEST_PRESETS[currentPresetIdx].name,
                roundPass ? "PASS" : "FAIL",
                presetCyclesOk, presetCyclesTotal, curAvgDhcp, curLoss, row.lastTempStr, row.lastHwErr);

  return true;
}

void DutStats::printFinalMatrixTable() {
  uint32_t elapsedMin = (millis() - firstSeenMs) / 60000;
  Serial.println("\n================ НАКОПИТЕЛЬНАЯ СВОДНАЯ ТАБЛИЦА ================");
  Serial.printf("Tester v%s | DUT MAC: %02X:%02X:%02X:%02X:%02X:%02X | Этап 1: %s (%d/100, Grade %c) | Кругов: %lu | Время: %lu мин\n",
                TESTER_FW_VERSION,
                bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5],
                stage1Pass ? "PASS" : "FAIL", stage1Score, stage1Grade,
                matrixRound, elapsedMin);
  Serial.println("---------------------------------------------------------------------------------------------------");
  Serial.println("Режим (CPU / Sleep / TX)  | Круги OK | Conn    | DHCP ср | Потери | IDX  | Temp (dT)       | HW/MEM");
  Serial.println("---------------------------------------------------------------------------------------------------");
  for (int i = 0; i < PRESET_COUNT; i++) {
    const MatrixRow& r = matrixResults[i];
    if (r.roundsCount == 0) continue;
    uint32_t avgDhcp = r.cyclesOk > 0 ? (uint32_t)(r.dhcpTimeSum / r.cyclesOk) : 0;
    float loss = r.pktsSent > 0 ? (100.0f * (r.pktsSent - r.pktsRecv) / r.pktsSent) : 0.0f;
    Serial.printf("%-25s | %3lu/%-4lu | %3lu/%-3lu | %4lu мс | %5.1f%% | %4lu | %-15s | %s\n",
    TEST_PRESETS[i].name,
    r.roundsPassed, r.roundsCount,
    r.cyclesOk, r.cyclesTotal,
    avgDhcp, loss, r.lastCpuIdx, r.lastTempStr, r.lastHwErr);
  }
  Serial.println("===================================================================================================");
  Serial.printf("Запуск следующего круга матрицы (Круг #%lu)... Для смены платы отключите DUT.\n\n",
  matrixRound + 1);
}
