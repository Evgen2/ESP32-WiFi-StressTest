/* mem_test.h */
#pragma once
#include <Arduino.h>

struct MemTestResult {
  bool ok;
  float sramSpeedMBs;
  float flashSpeedMBs;
  bool hasPsram;
  float psramSpeedMBs;
  char failReason[32];
};

MemTestResult runFullMemoryTest();
String formatMemTestReport(const MemTestResult& res);
