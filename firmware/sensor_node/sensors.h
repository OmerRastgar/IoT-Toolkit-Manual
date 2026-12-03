#pragma once
// ==========================================================================
//  SENSOR DRIVER LAYER
//  Each sensor is compiled in only if its EN_xxx switch is 1, so students
//  only need to install the libraries for the sensors they actually use.
//  API:  sensorsBegin()  once in setup()
//        sensorsLoop()   every loop() (background sampling / parsing)
//        sensorsRead(d)  fills a JSON document with flat key/value fields
// ==========================================================================
#include <Arduino.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <SPI.h>
#include "node_config.h"

#define IS_ADC2_PIN(p) ((p)==0||(p)==2||(p)==4||(p)==12||(p)==13||(p)==14||(p)==15||(p)==25||(p)==26||(p)==27)
#if EN_MQ_ANALOG
  static_assert(!IS_ADC2_PIN(MQ_PIN), "MQ_PIN is on ADC2 (unusable with WiFi/mesh). Use GPIO 32-39.");
#endif
#if EN_ANALOG_EXTRA
  static_assert(!IS_ADC2_PIN(ANALOG_EXTRA_PIN), "ANALOG_EXTRA_PIN is on ADC2. Use GPIO 32-39.");
#endif

// ---------------- library includes + instances ----------------
#if EN_DHT22
  #include <DHT.h>
  static DHT dht(DHT_PIN, DHT22);
#endif
#if EN_DS18B20
  #include <OneWire.h>
  #include <DallasTemperature.h>
  static OneWire oneWire(ONEWIRE_PIN);
  static DallasTemperature ds18(&oneWire);
  static uint8_t ds18Count = 0;
#endif
#if EN_BME280
  #include <Adafruit_BME280.h>
  static Adafruit_BME280 bme280;
  static bool bme280Ok = false;
#endif
#if EN_BME680
  #include <Adafruit_BME680.h>
  static Adafruit_BME680 bme680;
  static bool bme680Ok = false;
#endif
#if EN_SGP30
  #include <Adafruit_SGP30.h>
  static Adafruit_SGP30 sgp30;
  static bool sgp30Ok = false;
  static uint16_t sgpTvoc = 0, sgpEco2 = 0;
  static bool sgpValid = false;
#endif
#if EN_MPU6050
  #include <I2Cdev.h>
  #include <MPU6050.h>
  static MPU6050 mpu(MPU_ADDR);
  static bool mpuOk = false;
  static int16_t mpuAx = 0, mpuAy = 0, mpuAz = 0;
  static double mpuSumSq = 0;
  static float mpuPeak = 0;
  static uint32_t mpuN = 0;
#endif
#if EN_PMS5003
  static uint8_t pmsBuf[32];
  static uint8_t pmsIdx = 0;
  static uint16_t pmsPm1 = 0, pmsPm25 = 0, pmsPm10 = 0, pmsC03 = 0, pmsC05 = 0;
  static unsigned long pmsLast = 0;
#endif

// ---------------- helpers ----------------
static void put(JsonDocument& d, const char* key, float v, uint8_t dec = 2) {
  if (isnan(v)) return;
  float m = powf(10.0f, (float)dec);
  d[String(key)] = roundf(v * m) / m;      // String(key) forces a safe copy of the key
}
static void putIdx(JsonDocument& d, const char* prefix, int i, float v, uint8_t dec = 2) {
  char k[20];
  snprintf(k, sizeof(k), "%s%d", prefix, i);
  put(d, k, v, dec);
}
#if EN_MQ_ANALOG || EN_ANALOG_EXTRA
static float adcAvgRaw(int pin, int n = 16) {
  uint32_t acc = 0;
  for (int i = 0; i < n; i++) { acc += analogRead(pin); delayMicroseconds(200); }
  return acc / (float)n;
}
static float adcAvgMv(int pin, int n = 16) {
  uint32_t acc = 0;
  for (int i = 0; i < n; i++) { acc += analogReadMilliVolts(pin); delayMicroseconds(200); }
  return acc / (float)n;
}
#endif
#if EN_MCP3008
static uint16_t mcpRead(uint8_t ch) {
  SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
  digitalWrite(MCP3008_CS, LOW);
  SPI.transfer(0x01);
  uint8_t hi = SPI.transfer(0x80 | (ch << 4));   // single-ended
  uint8_t lo = SPI.transfer(0x00);
  digitalWrite(MCP3008_CS, HIGH);
  SPI.endTransaction();
  return ((hi & 0x03) << 8) | lo;
}
#endif

// ---------------- validity bits (field "v") ----------------
// One bit per sensor: 1 = this cycle's read was valid. Bit numbers are FIXED so logs
// from different profiles are comparable. "ve" (diag block) = which bits are enabled.
enum SensorBit : uint8_t {
  SB_DHT22 = 0, SB_DIN = 1, SB_DS18B20 = 2, SB_MQ = 3, SB_ADC = 4, SB_BME280 = 5, SB_BME680 = 6,
  SB_SGP30 = 7, SB_MPU6050 = 8, SB_MCP3008 = 9, SB_MAX6675 = 10, SB_PMS5003 = 11, SB_MHZ19 = 12
};
#define SENSOR_BIT_LEGEND "dht22=0,din=1,ds18b20=2,mq=3,adc=4,bme280=5,bme680=6,sgp30=7,mpu6050=8,mcp3008=9,max6675=10,pms5003=11,mhz19=12"
static uint32_t sensorValid = 0;
static inline void vmark(SensorBit b, bool ok) { if (ok) sensorValid |= (1UL << b); }
static const uint32_t sensorEnabledMask =
  (EN_DHT22 ? (1UL << SB_DHT22) : 0) | (EN_DIGITAL_IN ? (1UL << SB_DIN) : 0) |
  (EN_DS18B20 ? (1UL << SB_DS18B20) : 0) | (EN_MQ_ANALOG ? (1UL << SB_MQ) : 0) |
  (EN_ANALOG_EXTRA ? (1UL << SB_ADC) : 0) | (EN_BME280 ? (1UL << SB_BME280) : 0) |
  (EN_BME680 ? (1UL << SB_BME680) : 0) | (EN_SGP30 ? (1UL << SB_SGP30) : 0) |
  (EN_MPU6050 ? (1UL << SB_MPU6050) : 0) | (EN_MCP3008 ? (1UL << SB_MCP3008) : 0) |
  (EN_MAX6675 ? (1UL << SB_MAX6675) : 0) | (EN_PMS5003 ? (1UL << SB_PMS5003) : 0) |
  (EN_MHZ19 ? (1UL << SB_MHZ19) : 0);
#if EN_SGP30
  static unsigned long sgpLastOk = 0;
#endif

// ---------------- begin ----------------
static void sensorsBegin() {
  Serial.println("[sensors] initialising enabled sensors");
#if NEED_I2C
  Wire.begin(I2C_SDA, I2C_SCL);
#endif
#if NEED_SPI
  SPI.begin(SPI_SCK, SPI_MISO, SPI_MOSI);
#endif
#if EN_DHT22
  dht.begin();                              Serial.println("[sensors] DHT22 enabled");
#endif
#if EN_DIGITAL_IN
  pinMode(DIGITAL_IN_PIN, DIGITAL_IN_PULLUP ? INPUT_PULLUP : INPUT);
  Serial.println("[sensors] digital input enabled");
#endif
#if EN_DS18B20
  ds18.begin(); ds18.setResolution(10);
  ds18Count = ds18.getDeviceCount();
  Serial.printf("[sensors] DS18B20 found: %u\n", ds18Count);
#endif
#if EN_MQ_ANALOG
  analogSetPinAttenuation(MQ_PIN, ADC_11db);
  Serial.println("[sensors] MQ analog enabled");
#endif
#if EN_ANALOG_EXTRA
  analogSetPinAttenuation(ANALOG_EXTRA_PIN, ADC_11db);
  Serial.println("[sensors] extra analog enabled");
#endif
#if EN_BME280
  bme280Ok = bme280.begin(BME280_ADDR);
  Serial.printf("[sensors] BME280 %s\n", bme280Ok ? "OK" : "NOT FOUND (check address/wiring)");
#endif
#if EN_BME680
  bme680Ok = bme680.begin(BME680_ADDR);
  if (bme680Ok) {
    bme680.setTemperatureOversampling(BME680_OS_8X);
    bme680.setHumidityOversampling(BME680_OS_2X);
    bme680.setPressureOversampling(BME680_OS_4X);
    bme680.setIIRFilterSize(BME680_FILTER_SIZE_3);
    bme680.setGasHeater(320, 150);          // 320 C for 150 ms
  }
  Serial.printf("[sensors] BME680 %s\n", bme680Ok ? "OK" : "NOT FOUND (check address/wiring)");
#endif
#if EN_SGP30
  sgp30Ok = sgp30.begin();
  Serial.printf("[sensors] SGP30 %s\n", sgp30Ok ? "OK" : "NOT FOUND");
#endif
#if EN_MPU6050
  mpu.initialize();
  mpuOk = mpu.testConnection();
  Serial.printf("[sensors] MPU6050 %s\n", mpuOk ? "OK" : "NOT FOUND");
#endif
#if EN_MCP3008
  pinMode(MCP3008_CS, OUTPUT); digitalWrite(MCP3008_CS, HIGH);
  Serial.println("[sensors] MCP3008 (SPI) enabled");
#endif
#if EN_MAX6675
  pinMode(MAX6675_CS, OUTPUT); digitalWrite(MAX6675_CS, HIGH);
  Serial.println("[sensors] MAX6675 (SPI) enabled");
#endif
#if EN_PMS5003
  Serial2.begin(PMS_BAUD, SERIAL_8N1, UART_RX, UART_TX);
  Serial.println("[sensors] PMS5003 (UART) enabled");
#endif
#if EN_MHZ19
  Serial2.begin(MHZ_BAUD, SERIAL_8N1, UART_RX, UART_TX);
  Serial2.setTimeout(300);
  Serial.println("[sensors] MH-Z19 (UART) enabled");
#endif
}

// ---------------- background work (call every loop) ----------------
static void sensorsLoop() {
#if EN_SGP30
  static unsigned long lastSgp = 0;
  if (sgp30Ok && millis() - lastSgp >= 1000) {       // SGP30 wants a 1 Hz cadence
    lastSgp = millis();
    if (sgp30.IAQmeasure()) { sgpTvoc = sgp30.TVOC; sgpEco2 = sgp30.eCO2; sgpValid = true; sgpLastOk = millis(); }
  }
#endif
#if EN_MPU6050
  static unsigned long lastMpu = 0;
  if (mpuOk && millis() - lastMpu >= 20) {           // ~50 Hz sampling
    lastMpu = millis();
    mpu.getAcceleration(&mpuAx, &mpuAy, &mpuAz);
    float gx = mpuAx / 16384.0f, gy = mpuAy / 16384.0f, gz = mpuAz / 16384.0f;
    float dev = sqrtf(gx * gx + gy * gy + gz * gz) - 1.0f;   // remove gravity
    mpuSumSq += (double)dev * dev;
    if (fabsf(dev) > mpuPeak) mpuPeak = fabsf(dev);
    mpuN++;
  }
#endif
#if EN_PMS5003
  while (Serial2.available()) {                      // parse the 32-byte PMS frame
    uint8_t b = Serial2.read();
    if (pmsIdx == 0) { if (b == 0x42) pmsBuf[pmsIdx++] = b; continue; }
    if (pmsIdx == 1) {
      if (b == 0x4D) pmsBuf[pmsIdx++] = b;
      else if (b == 0x42) pmsBuf[0] = b;
      else pmsIdx = 0;
      continue;
    }
    pmsBuf[pmsIdx++] = b;
    if (pmsIdx == 32) {
      pmsIdx = 0;
      uint16_t sum = 0;
      for (int i = 0; i < 30; i++) sum += pmsBuf[i];
      if (sum == (uint16_t)((pmsBuf[30] << 8) | pmsBuf[31])) {
        auto w = [](int i) { return (uint16_t)((pmsBuf[4 + 2 * i] << 8) | pmsBuf[5 + 2 * i]); };
        pmsPm1 = w(3); pmsPm25 = w(4); pmsPm10 = w(5);   // atmospheric values
        pmsC03 = w(6); pmsC05 = w(7);                    // particles >0.3um / >0.5um per 0.1 L
        pmsLast = millis();
      }
    }
  }
#endif
}

// ---------------- one reading -> JSON fields ----------------
// Invalid values are NOT written (so a missing field never looks like a real 0.0);
// the matching bit in sensorValid stays 0 instead. Returns fields added.
static size_t sensorsRead(JsonDocument& d) {
  size_t before = d.size();
  sensorValid = 0;

#if EN_DHT22
  {
    float t = dht.readTemperature(), h = dht.readHumidity();
    put(d, "dht_t", t, 1);
    put(d, "dht_h", h, 1);
    vmark(SB_DHT22, !isnan(t) && !isnan(h));
  }
#endif
#if EN_DIGITAL_IN
  d["din"] = digitalRead(DIGITAL_IN_PIN);
  vmark(SB_DIN, true);
#endif
#if EN_DS18B20
  {
    bool any = false;
    ds18.requestTemperatures();
    for (uint8_t i = 0; i < ds18Count && i < 4; i++) {
      float t = ds18.getTempCByIndex(i);
      if (t != DEVICE_DISCONNECTED_C && t > -100.0f) { putIdx(d, "ds_t", i, t, 2); any = true; }
    }
    vmark(SB_DS18B20, any);
  }
#endif
#if EN_MQ_ANALOG
  {
    float raw = adcAvgRaw(MQ_PIN);
    put(d, "mq_raw", raw, 0);
    put(d, "mq_mv",  adcAvgMv(MQ_PIN), 0);
    d["mq_warm"] = (millis() > (unsigned long)MQ_WARMUP_S * 1000UL) ? 1 : 0;
    vmark(SB_MQ, raw > 0.0f && raw < 4095.0f);          // 0 or full-scale = disconnected/saturated
  }
#endif
#if EN_ANALOG_EXTRA
  {
    float raw = adcAvgRaw(ANALOG_EXTRA_PIN);
    put(d, "adc_raw", raw, 0);
    put(d, "adc_mv",  adcAvgMv(ANALOG_EXTRA_PIN), 0);
    vmark(SB_ADC, raw > 0.0f && raw < 4095.0f);
  }
#endif
#if EN_BME280
  if (bme280Ok) {
    float t = bme280.readTemperature();
    put(d, "bme_t", t, 2);
    put(d, "bme_h", bme280.readHumidity(), 1);
    put(d, "bme_p", bme280.readPressure() / 100.0f, 1);
    vmark(SB_BME280, !isnan(t));
  }
#endif
#if EN_BME680
  {
    bool ok = bme680Ok && bme680.performReading();      // blocks ~200 ms
    if (ok) {
      put(d, "bme6_t", bme680.temperature, 2);
      put(d, "bme6_h", bme680.humidity, 1);
      put(d, "bme6_p", bme680.pressure / 100.0f, 1);
      put(d, "bme6_gas_kohm", bme680.gas_resistance / 1000.0f, 2);
    }
    vmark(SB_BME680, ok);
  }
#endif
#if EN_SGP30
  {
    bool ok = sgpValid && (millis() - sgpLastOk < 3000);
    if (ok) { d["sgp_tvoc"] = sgpTvoc; d["sgp_eco2"] = sgpEco2; }
    vmark(SB_SGP30, ok);
  }
#endif
#if EN_MPU6050
  if (mpuOk) {
    bool ok = mpuN > 0;
    put(d, "mpu_ax", mpuAx / 16384.0f, 3);
    put(d, "mpu_ay", mpuAy / 16384.0f, 3);
    put(d, "mpu_az", mpuAz / 16384.0f, 3);
    if (ok) {
      put(d, "mpu_rms",  sqrtf((float)(mpuSumSq / mpuN)), 4);
      put(d, "mpu_peak", mpuPeak, 4);
    }
    mpuSumSq = 0; mpuPeak = 0; mpuN = 0;                // new window each report
    vmark(SB_MPU6050, ok);
  }
#endif
#if EN_MCP3008
  {
    bool anyCh = false, allZero = true, allMax = true;
    for (uint8_t ch = 0; ch < 8; ch++) {
      if (!(MCP3008_CHANNEL_MASK & (1 << ch))) continue;
      uint32_t acc = 0;
      for (int i = 0; i < 4; i++) acc += mcpRead(ch);
      float v = acc / 4.0f;
      putIdx(d, "mcp", ch, v, 0);                       // 0..1023
      anyCh = true;
      if (v > 0.0f) allZero = false;
      if (v < 1023.0f) allMax = false;
    }
    vmark(SB_MCP3008, anyCh && !allZero && !allMax);    // all-0 / all-1023 = MISO floating or stuck
  }
#endif
#if EN_MAX6675
  {
    SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
    digitalWrite(MAX6675_CS, LOW);
    uint16_t v = SPI.transfer16(0x0000);
    digitalWrite(MAX6675_CS, HIGH);
    SPI.endTransaction();
    bool ok = !(v & 0x4) && v != 0xFFFF;                // bit 2 set = thermocouple open
    if (ok) put(d, "tc_c", (v >> 3) * 0.25f, 2);
    vmark(SB_MAX6675, ok);
  }
#endif
#if EN_PMS5003
  {
    bool ok = pmsLast && millis() - pmsLast < 5000;
    if (ok) { d["pm1"] = pmsPm1; d["pm25"] = pmsPm25; d["pm10"] = pmsPm10; d["pc03"] = pmsC03; d["pc05"] = pmsC05; }
    vmark(SB_PMS5003, ok);
  }
#endif
#if EN_MHZ19
  {
    bool ok = false;
    while (Serial2.available()) Serial2.read();
    const uint8_t cmd[9] = {0xFF, 0x01, 0x86, 0, 0, 0, 0, 0, 0x79};
    Serial2.write(cmd, 9);
    uint8_t r[9];
    if (Serial2.readBytes(r, 9) == 9 && r[0] == 0xFF && r[1] == 0x86) {
      uint8_t cs = 0;
      for (int i = 1; i < 8; i++) cs += r[i];
      cs = 0xFF - cs + 1;
      if (cs == r[8]) { d["co2_ppm"] = r[2] * 256 + r[3]; ok = true; }
    }
    vmark(SB_MHZ19, ok);
  }
#endif

  return d.size() - before;
}
