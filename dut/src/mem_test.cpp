/* mem_test.cpp */
#include "mem_test.h"
#include <esp_heap_caps.h>
#include <esp_timer.h>
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  #include "esp_flash.h"
#else
  #include "esp_spi_flash.h"
#endif

MemTestResult runFullMemoryTest() {
  MemTestResult res = {true, 0.0f, 0.0f, false, 0.0f, "NONE"};

  const size_t BLOCK_SIZE = 16384; // 16 КБ (легко влезает в кучу при работающем Wi-Fi)
  const size_t WORDS = BLOCK_SIZE / sizeof(uint32_t);

  // 1. Тест внутренней SRAM (целостность бит/адресов + скорость)
  uint32_t* sramA = (uint32_t*)heap_caps_malloc(BLOCK_SIZE, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
  uint32_t* sramB = (uint32_t*)heap_caps_malloc(BLOCK_SIZE, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);

  if (!sramA || !sramB) {
    if (sramA) heap_caps_free(sramA);
    if (sramB) heap_caps_free(sramB);
    res.ok = false;
    snprintf(res.failReason, sizeof(res.failReason), "SRAM_ALLOC_FAIL");
    return res;
  }

  const uint32_t patterns[] = {0x00000000, 0xFFFFFFFF, 0xAAAAAAAA, 0x55555555};
  for (uint32_t pat : patterns) {
    for (size_t i = 0; i < WORDS; i++) {
      sramA[i] = pat ^ (uint32_t)(i * 0x9E3779B9);
    }
    for (size_t i = 0; i < WORDS; i++) {
      uint32_t expected = pat ^ (uint32_t)(i * 0x9E3779B9);
      if (sramA[i] != expected) {
        res.ok = false;
        snprintf(res.failReason, sizeof(res.failReason), "SRAM_BIT_ERR");
        heap_caps_free(sramA);
        heap_caps_free(sramB);
        return res;
      }
    }
  }

  // Замер скорости SRAM (80 проходов по 16 КБ = 1.25 МБ)
  int64_t t0 = esp_timer_get_time();
  for (int r = 0; r < 80; r++) {
    memcpy(sramB, sramA, BLOCK_SIZE);
  }
  int64_t dtUs = esp_timer_get_time() - t0;
  res.sramSpeedMBs = (dtUs > 0) ? ((80.0f * BLOCK_SIZE) / (float)dtUs) : 0.0f;

  float minSramSpeed = 150.0f * ((float)getCpuFrequencyMhz() / 240.0f);
  if (res.sramSpeedMBs < minSramSpeed) {    
    res.ok = false;
    snprintf(res.failReason, sizeof(res.failReason), "SRAM_SLOW");
  }

  // 2. Тест скорости и стабильности чтения SPI Flash (16 проходов по 16 КБ = 256 КБ с 0x10000)
  uint32_t refHash = 0;
  t0 = esp_timer_get_time();
  for (int r = 0; r < 16; r++) {
    esp_err_t err;

#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  // NULL означает использование основного (встроенного) SPI Flash чипа
   err = esp_flash_read(NULL,  sramA, 0x10000, BLOCK_SIZE);
#else
   err = spi_flash_read(0x10000, sramA, BLOCK_SIZE);
#endif
    
    if (err != ESP_OK) 
    {
      res.ok = false;
      snprintf(res.failReason, sizeof(res.failReason), "FLASH_READ_ERR");
      break;
    }
    uint32_t hash = 0;
    for (size_t i = 0; i < WORDS; i++) {
      hash = (hash << 5) ^ (hash >> 27) ^ sramA[i];
    }
    if (r == 0) {
      refHash = hash;
    } else if (hash != refHash) {
      res.ok = false;
      snprintf(res.failReason, sizeof(res.failReason), "FLASH_CRC_ERR");
      break;
    }
  }
  dtUs = esp_timer_get_time() - t0;
  res.flashSpeedMBs = (dtUs > 0) ? ((16.0f * BLOCK_SIZE) / (float)dtUs) : 0.0f;
  
  float minFlashSpeed = 6.0f * ((float)getCpuFrequencyMhz() / 240.0f);
  if (res.ok && res.flashSpeedMBs < minFlashSpeed) {
    res.ok = false;
    snprintf(res.failReason, sizeof(res.failReason), "FLASH_SLOW");
  }

  heap_caps_free(sramA);
  heap_caps_free(sramB);

  // 3. Проверка внешней PSRAM (если установлена на модуле)
  if (psramFound()) {
    res.hasPsram = true;
    uint32_t* psramBuf = (uint32_t*)heap_caps_malloc(BLOCK_SIZE, MALLOC_CAP_SPIRAM);
    if (!psramBuf) {
      res.ok = false;
      snprintf(res.failReason, sizeof(res.failReason), "PSRAM_ALLOC_ERR");
      return res;
    }

    for (size_t i = 0; i < WORDS; i++) {
      psramBuf[i] = 0xA5A55A5A ^ (uint32_t)(i * 0x9E3779B9);
    }
    for (size_t i = 0; i < WORDS; i++) {
      if (psramBuf[i] != (0xA5A55A5A ^ (uint32_t)(i * 0x9E3779B9))) {
        res.ok = false;
        snprintf(res.failReason, sizeof(res.failReason), "PSRAM_BIT_ERR");
        heap_caps_free(psramBuf);
        return res;
      }
    }

    t0 = esp_timer_get_time();
    for (int r = 0; r < 40; r++) {
      memset(psramBuf, r, BLOCK_SIZE);
    }
    dtUs = esp_timer_get_time() - t0;
    res.psramSpeedMBs = (dtUs > 0) ? ((40.0f * BLOCK_SIZE) / (float)dtUs) : 0.0f;
    heap_caps_free(psramBuf);
  }

  return res;
}

String formatMemTestReport(const MemTestResult& res) {
  char buf[128];
  if (res.hasPsram) {
    snprintf(buf, sizeof(buf), "MEM:%s|SRAM=%.0fMBs|FLASH=%.1fMBs|PSRAM=%.1fMBs|ERR=%s",
             res.ok ? "OK" : "FAIL", res.sramSpeedMBs, res.flashSpeedMBs, res.psramSpeedMBs, res.failReason);
  } else {
    snprintf(buf, sizeof(buf), "MEM:%s|SRAM=%.0fMBs|FLASH=%.1fMBs|PSRAM=NO|ERR=%s",
             res.ok ? "OK" : "FAIL", res.sramSpeedMBs, res.flashSpeedMBs, res.failReason);
  }
  return String(buf);
}