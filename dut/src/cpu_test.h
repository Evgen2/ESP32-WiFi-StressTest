/* cpu_test.h */
#pragma once
#include <Arduino.h>

struct CpuTestResult {
  bool ok;
  uint32_t cpuFreqMhz;
  uint32_t perfIndex;   // Нормированный индекс (~1000 на 240 МГц, ~666 на 160, ~333 на 80)
  uint8_t cores;
  uint16_t revision;
  uint32_t flashMhz;
  const char* flashModeStr;
  char failReason[24];
};

CpuTestResult runCpuAndChipTest();
String formatCpuTestReport(const CpuTestResult& res);
