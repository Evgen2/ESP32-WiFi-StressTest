/* cpu_test.cpp */


#include "cpu_test.h"
#include <esp_chip_info.h>
#include <esp_timer.h>
#include <math.h>

static const char* getFlashModeName(FlashMode_t mode) {
  switch (mode) {
    case FM_QIO:  return "QIO";
    case FM_QOUT: return "QOUT";
    case FM_DIO:  return "DIO";
    case FM_DOUT: return "DOUT";
    default:      return "UNK";
  }
}

CpuTestResult runCpuAndChipTest() {
  CpuTestResult res = {true, getCpuFrequencyMhz(), 0, 0, 0, 0, "UNK", "NONE"};

  // 1. Паспорт чипа и шины Flash
  esp_chip_info_t chip_info;
  esp_chip_info(&chip_info);
  res.cores = chip_info.cores;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  res.revision = chip_info.revision;
#else
  res.revision = chip_info.full_revision;
#endif  
  res.flashMhz = ESP.getFlashChipSpeed() / 1000000;
  res.flashModeStr = getFlashModeName(ESP.getFlashChipMode());

  if (res.cores < 2) {
    res.ok = false;
    snprintf(res.failReason, sizeof(res.failReason), "SINGLE_CORE");
  }

  // 2. Стресс-тест ALU + FPU с аналитическим эталоном (sin^2(x) + cos^2(x) == 1.0)
  auto runWorkload = [](uint32_t& outAlu, float& outFpu) {
    uint32_t alu = 0x12345678;
    float fpu = 0.0f;
    for (int i = 1; i <= 12000; i++) {
      alu = (alu * 1664525UL + 1013904223UL) ^ (uint32_t)(i << 3);

      float x = (float)i * 0.001f;
      float s = sinf(x);
      float c = cosf(x);
      fpu += (s * s + c * c) + sqrtf(4.0f) - 2.0f;
    }
    outAlu = alu;
    outFpu = fpu;
  };

  uint32_t alu1 = 0, alu2 = 0;
  float fpu1 = 0.0f, fpu2 = 0.0f;

  int64_t t0 = esp_timer_get_time();
  runWorkload(alu1, fpu1);
  int64_t dtUs = esp_timer_get_time() - t0;

  runWorkload(alu2, fpu2); // Второй прогон для отлова плавающих сбоев

  // Сверяем и с аналитическим эталоном (12000.0f), и между двумя прогонами
  if (isnan(fpu1) || isinf(fpu1) || fabsf(fpu1 - 12000.0f) > 0.05f || alu1 != alu2 || fabsf(fpu1 - fpu2) > 0.0001f) {
    res.ok = false;
    snprintf(res.failReason, sizeof(res.failReason), "FPU_MATH_ERR");
  }

  // Нормируем индекс производительности (~1000 баллов на 240 МГц)
  if (dtUs > 0) {
    res.perfIndex = (uint32_t)((34300.0f * 1000.0f) / (float)dtUs);
  }

  uint32_t expectedIndex = (res.cpuFreqMhz * 1000) / 240;
  if (res.ok && res.perfIndex < (expectedIndex * 75) / 100) {
    res.ok = false;
    snprintf(res.failReason, sizeof(res.failReason), "CPU_CLOCK_LOW");
  }

  return res;
}

String formatCpuTestReport(const CpuTestResult& res) {
  char buf[140];
  snprintf(buf, sizeof(buf), "CPU:%s|FREQ=%luMHz|IDX=%lu|CORES=%u|REV=%u|FLASH=%luMHz_%s|ERR=%s",
           res.ok ? "OK" : "FAIL",
           res.cpuFreqMhz, res.perfIndex,
           res.cores, res.revision,
           res.flashMhz, res.flashModeStr,
           res.failReason);
  return String(buf);
}
