#pragma once
// ==========================================================================
//  SENSOR NODE CONFIG  -  the ONLY file a student needs to edit
//  Step 1: name the node      Step 2: pick a PROFILE (or CUSTOM)
//  Step 3: check pins match your wiring
// ==========================================================================

// ---------- 1. NODE IDENTITY ----------
#define NODE_NAME          "gas-node-1"   // appears in every record ("name")
#define SEND_INTERVAL_MS   5000           // how often a reading is sent
#define STATUS_LED_PIN     2              // blinks on each send, -1 = off

// ---------- 1b. METRICS LOGGING (what the paper's metrics are computed from) ----------
#define DIAG_EVERY_N       10     // every Nth message also carries heap/up/rst/rssi/rd_ms/ve
#define USE_MESH_TIME      1      // 1 = add "mt" (painlessMesh shared time, us) to every message
#define NODE_SERIAL_LOG    1      // 1 = print RUN / TX / EVT lines on Serial (115200)

// ---------- 2. PICK A PROFILE ----------
#define PROFILE_CUSTOM        0   // you choose every sensor below
#define PROFILE_GAS_BASIC     1   // MQ analog gas sensor + DHT22 (cheapest kit)
#define PROFILE_GAS_PRO       2   // MQ + BME680 + SGP30 + PMS5003 (full air-quality set)
#define PROFILE_ENVIRONMENT   3   // DHT22 + DS18B20 + BME280
#define PROFILE_VIBRATION     4   // MPU6050 RMS/peak vibration features

#define NODE_PROFILE   PROFILE_GAS_BASIC

#if NODE_PROFILE == PROFILE_CUSTOM
  // ===== CUSTOM: set each to 1 to enable =====
  // --- Digital / single-wire ---
  #define EN_DHT22        0   // DHT22 temp+humidity            (GPIO, proprietary 1-wire)
  #define EN_DIGITAL_IN   0   // plain digital input (PIR, reed, MQ "DO" pin)
  // --- 1-Wire ---
  #define EN_DS18B20      0   // Dallas DS18B20 temperature (up to 4 on one bus)
  // --- Analog (internal ADC) ---
  #define EN_MQ_ANALOG    0   // MQ-2/3/4/5/7/8/9/135 analog output
  #define EN_ANALOG_EXTRA 0   // any other analog sensor on a 2nd ADC pin
  // --- I2C ---
  #define EN_BME280       0   // temp / humidity / pressure
  #define EN_BME680       0   // temp / humidity / pressure / gas resistance (VOC)
  #define EN_SGP30        0   // TVOC + eCO2
  #define EN_MPU6050      0   // accelerometer -> RMS + peak vibration
  #define EN_LCD          0   // 16x2 PCF8574 status display
  // --- SPI ---
  #define EN_MCP3008      0   // 8-ch 10-bit external ADC (several MQ sensors)
  #define EN_MAX6675      0   // K-type thermocouple amplifier
  // --- UART (only ONE UART sensor at a time) ---
  #define EN_PMS5003      0   // particulate matter PM1/2.5/10
  #define EN_MHZ19        0   // MH-Z19B/C CO2 (ppm)
#elif NODE_PROFILE == PROFILE_GAS_BASIC
  #define EN_MQ_ANALOG    1
  #define EN_DHT22        1
#elif NODE_PROFILE == PROFILE_GAS_PRO
  #define EN_MQ_ANALOG    1
  #define EN_BME680       1
  #define EN_SGP30        1
  #define EN_PMS5003      1
#elif NODE_PROFILE == PROFILE_ENVIRONMENT
  #define EN_DHT22        1
  #define EN_DS18B20      1
  #define EN_BME280       1
#elif NODE_PROFILE == PROFILE_VIBRATION
  #define EN_MPU6050      1
#endif

// Anything not enabled above defaults to OFF
#ifndef EN_DHT22
  #define EN_DHT22 0
#endif
#ifndef EN_DIGITAL_IN
  #define EN_DIGITAL_IN 0
#endif
#ifndef EN_DS18B20
  #define EN_DS18B20 0
#endif
#ifndef EN_MQ_ANALOG
  #define EN_MQ_ANALOG 0
#endif
#ifndef EN_ANALOG_EXTRA
  #define EN_ANALOG_EXTRA 0
#endif
#ifndef EN_BME280
  #define EN_BME280 0
#endif
#ifndef EN_BME680
  #define EN_BME680 0
#endif
#ifndef EN_SGP30
  #define EN_SGP30 0
#endif
#ifndef EN_MPU6050
  #define EN_MPU6050 0
#endif
#ifndef EN_LCD
  #define EN_LCD 0
#endif
#ifndef EN_MCP3008
  #define EN_MCP3008 0
#endif
#ifndef EN_MAX6675
  #define EN_MAX6675 0
#endif
#ifndef EN_PMS5003
  #define EN_PMS5003 0
#endif
#ifndef EN_MHZ19
  #define EN_MHZ19 0
#endif

// ---------- 3. ML LABELLING ----------
// Every record carries a "label" so the data is training-ready.
// Press the button (GPIO to GND) to cycle labels while you expose the sensor
// to a new condition, e.g. clean air -> alcohol vapour -> smoke.
#define DATA_LABELS          {"clean_air", "alcohol", "smoke", "cooking"}
#define DEFAULT_LABEL_INDEX  0
#define LABEL_BUTTON_PIN     33     // -1 = no button (label stays fixed)

// ---------- 4. PINS (ESP32 dev board) ----------
// Analog sensors MUST be on ADC1 pins (GPIO 32-39): ADC2 does not work while WiFi/mesh is on.
#define DHT_PIN              14
#define ONEWIRE_PIN          4      // needs 4.7k pull-up to 3V3
#define DIGITAL_IN_PIN       27
#define DIGITAL_IN_PULLUP    1
#define MQ_PIN               34     // ADC1  (use a voltage divider if the module outputs 5 V!)
#define ANALOG_EXTRA_PIN     35     // ADC1
#define MQ_WARMUP_S          120    // readings flagged mq_warm=0 until heater is warm

#define I2C_SDA              21
#define I2C_SCL              22
#define BME280_ADDR          0x76
#define BME680_ADDR          0x77
#define MPU_ADDR             0x68
#define LCD_ADDR             0x27

#define SPI_SCK              18
#define SPI_MISO             19
#define SPI_MOSI             23
#define MCP3008_CS           5
#define MCP3008_CHANNEL_MASK 0x0F   // bit n = read channel n (0x0F = CH0..CH3)
#define MAX6675_CS           25

#define UART_RX              16     // ESP32 RX <- sensor TX
#define UART_TX              17
#define PMS_BAUD             9600
#define MHZ_BAUD             9600

// ---------- DERIVED (do not edit) ----------
#define NEED_I2C   (EN_BME280 || EN_BME680 || EN_SGP30 || EN_MPU6050 || EN_LCD)
#define NEED_SPI   (EN_MCP3008 || EN_MAX6675)
#define NEED_UART  (EN_PMS5003 || EN_MHZ19)

#if EN_PMS5003 && EN_MHZ19
  #error "Only one UART sensor is supported at a time: disable EN_PMS5003 or EN_MHZ19."
#endif
#if EN_BME280 && EN_BME680
  #warning "BME280 and BME680 default to different I2C addresses (0x76/0x77) - check wiring."
#endif
