// ==========================================================
//  CyberGaar SENSOR NODE - plug-and-play + metrics logging
//  Edit ONLY node_config.h (profile / sensors / pins / metrics).
//
//  Serial output (115200), all CSV-ish, one line each:
//    RUN,...   header, once at boot (self-describing log)
//    EVT,ms,type,detail   events (boot, mesh changes, time adjust, send failures, label)
//    TX {json}            every message sent to the mesh
//  Metrics are computed AFTER the run from these raw values, never on the node.
// ==========================================================
#include "mesh_config.h"
#include "node_config.h"
#include "sensors.h"
#include <painlessMesh.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_system.h>

#if EN_LCD
  #include <LiquidCrystal_PCF8574.h>
  LiquidCrystal_PCF8574 lcd(LCD_ADDR);
  void lcdRow(uint8_t row, const char* text) {
    char buf[17];
    snprintf(buf, sizeof(buf), "%-16s", text);
    lcd.setCursor(0, row);
    lcd.print(buf);
  }
#endif

#define GW_TIMEOUT_MS 35000   // gateway announces itself every 10 s

static const char* LABELS[] = DATA_LABELS;
static const uint8_t NUM_LABELS = sizeof(LABELS) / sizeof(LABELS[0]);
static uint8_t labelIdx = DEFAULT_LABEL_INDEX;

Scheduler    userScheduler;
painlessMesh mesh;
uint32_t      gatewayId = 0;
unsigned long gwSeen = 0;
uint32_t      seqNo = 0;          // +1 per message, never reset while powered
uint32_t      bootCount = 0;      // +1 per restart, kept in flash (NVS)
uint32_t      sentCount = 0, sendFail = 0;
unsigned long ledOffAt = 0;

void sendReading();
Task taskSend(SEND_INTERVAL_MS, TASK_FOREVER, &sendReading);

// ---------------- logging helpers ----------------
static void evt(const char* type, const char* detail = "") {
#if NODE_SERIAL_LOG
  Serial.printf("EVT,%lu,%s,%s\n", (unsigned long)millis(), type, detail);
#endif
}
static void evtf(const char* type, const char* fmt, ...) {
#if NODE_SERIAL_LOG
  char d[96];
  va_list ap; va_start(ap, fmt);
  vsnprintf(d, sizeof(d), fmt, ap);
  va_end(ap);
  evt(type, d);
#endif
}
static const char* resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "poweron";
    case ESP_RST_EXT:       return "ext";
    case ESP_RST_SW:        return "sw";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "int_wdt";
    case ESP_RST_TASK_WDT:  return "task_wdt";
    case ESP_RST_WDT:       return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT:  return "brownout";
    default:                return "other";
  }
}

// ---------------- mesh callbacks ----------------
// Learn the gateway's node ID from its periodic hello so we can unicast.
void receivedCallback(uint32_t from, String &msg) {
  JsonDocument doc;
  if (deserializeJson(doc, msg)) return;
  const char* type = doc["type"] | "";
  if (strcmp(type, "gw") == 0) {
    if (gatewayId != from) evtf("gateway_found", "id=%u", (unsigned)from);
    gatewayId = from;
    gwSeen = millis();
  }
}
void changedConnectionsCallback() { evtf("mesh_change", "nodes=%u", (unsigned)mesh.getNodeList().size()); }
void newConnectionCallback(uint32_t id) { evtf("mesh_new_conn", "id=%u", (unsigned)id); }
void nodeTimeAdjustedCallback(int32_t offset) { evtf("mesh_time_adjust", "offset_us=%ld", (long)offset); }

// ---------------- one message ----------------
void sendReading() {
  JsonDocument doc;
  // --- fixed metadata, short keys (payload size is itself a test variable) ---
  doc["type"]   = "telemetry";
  doc["nodeId"] = mesh.getNodeId();
  doc["sv"]     = SCHEMA_VERSION;
  doc["name"]   = NODE_NAME;
  doc["seq"]    = seqNo;
  doc["boot"]   = bootCount;
  doc["label"]  = LABELS[labelIdx];

  // --- sensor values (+ validity) ---
  uint32_t msSample = millis();                 // when the sample was taken
  uint32_t t0us = micros();
  sensorsRead(doc);
  uint32_t rdUs = micros() - t0us;

  doc["v"]  = sensorValid;                      // 1 bit per sensor, legend in the RUN line
  doc["ms"] = msSample;
#if USE_MESH_TIME
  doc["mt"] = mesh.getNodeTime();               // painlessMesh shared time (us)
#endif

  // --- diagnostic block, every DIAG_EVERY_N-th message ---
  if (seqNo % DIAG_EVERY_N == 0) {
    doc["heap"]  = ESP.getMinFreeHeap();
    doc["up"]    = millis();
    doc["rst"]   = (int)esp_reset_reason();
    doc["rssi"]  = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : 0;   // link to parent, 0 = n/a
    doc["rd_ms"] = roundf(rdUs / 10.0f) / 100.0f;                         // sensor read time
    doc["ve"]    = sensorEnabledMask;
  }

  String msg;
  serializeJson(doc, msg);
  if (msg.length() > 1000) evtf("payload_big", "bytes=%u", (unsigned)msg.length());

  bool gwKnown = gatewayId != 0 && (millis() - gwSeen < GW_TIMEOUT_MS);
  bool ok = gwKnown ? mesh.sendSingle(gatewayId, msg) : mesh.sendBroadcast(msg);
  if (ok) sentCount++;
  else { sendFail++; evtf("send_fail", "seq=%lu gw_known=%d", (unsigned long)seqNo, gwKnown ? 1 : 0); }
  seqNo++;                                      // always advance: gaps = lost messages

#if NODE_SERIAL_LOG
  Serial.print("TX "); Serial.println(msg);
#endif
#if STATUS_LED_PIN >= 0
  digitalWrite(STATUS_LED_PIN, HIGH);
  ledOffAt = millis() + 100;
#endif
#if EN_LCD
  char row[17];
  snprintf(row, sizeof(row), "%s", LABELS[labelIdx]);
  lcdRow(0, row);
  snprintf(row, sizeof(row), "TX:%lu GW:%s", (unsigned long)sentCount, gwKnown ? "OK" : "--");
  lcdRow(1, row);
#endif
}

void setup() {
  Serial.begin(115200);
  esp_reset_reason_t rr = esp_reset_reason();

  // boot counter in flash: tells a restart from a lost run of messages
  Preferences prefs;
  prefs.begin("cg", false);
  bootCount = prefs.getUInt("boot", 0) + 1;
  prefs.putUInt("boot", bootCount);
  prefs.end();

#if STATUS_LED_PIN >= 0
  pinMode(STATUS_LED_PIN, OUTPUT);
#endif
#if LABEL_BUTTON_PIN >= 0
  pinMode(LABEL_BUTTON_PIN, INPUT_PULLUP);
#endif

  sensorsBegin();
#if EN_LCD
  lcd.begin(16, 2);
  lcd.setBacklight(255);
  lcdRow(0, NODE_NAME);
  lcdRow(1, "Joining mesh...");
#endif

  mesh.setDebugMsgTypes(ERROR | STARTUP);
  mesh.init(MESH_PREFIX, MESH_PASSWORD, &userScheduler, MESH_PORT);
  mesh.setContainsRoot(true);       // the gateway is the mesh root
  mesh.onReceive(&receivedCallback);
  mesh.onChangedConnections(&changedConnectionsCallback);
  mesh.onNewConnection(&newConnectionCallback);
  mesh.onNodeTimeAdjusted(&nodeTimeAdjustedCallback);

  userScheduler.addTask(taskSend);
  taskSend.enable();

#if NODE_SERIAL_LOG
  // Self-describing header: one line per run
  Serial.printf("RUN,%s,%s,%s,sv=%d,node=%u,name=%s,profile=%d,interval_ms=%d,boot=%lu,mesh_time=%d,diag_every=%d,ve=%lu,bits=%s\n",
                RUN_ID, FW_COMMIT, LIB_VERSIONS, SCHEMA_VERSION, (unsigned)mesh.getNodeId(), NODE_NAME,
                NODE_PROFILE, SEND_INTERVAL_MS, (unsigned long)bootCount, USE_MESH_TIME, DIAG_EVERY_N,
                (unsigned long)sensorEnabledMask, SENSOR_BIT_LEGEND);
#endif
  evtf("boot", "rst=%s boot=%lu heap_min=%u", resetName(rr), (unsigned long)bootCount, (unsigned)ESP.getMinFreeHeap());
}

void loop() {
  mesh.update();      // also runs the scheduler (keep loop non-blocking)
  sensorsLoop();      // background sampling / UART parsing

#if LABEL_BUTTON_PIN >= 0
  static bool lastBtn = HIGH;
  static unsigned long btnT = 0;
  bool b = digitalRead(LABEL_BUTTON_PIN);
  if (lastBtn == HIGH && b == LOW && millis() - btnT > 250) {
    btnT = millis();
    labelIdx = (labelIdx + 1) % NUM_LABELS;
    evtf("label", "%s", LABELS[labelIdx]);
  }
  lastBtn = b;
#endif
#if STATUS_LED_PIN >= 0
  if (ledOffAt && millis() > ledOffAt) { digitalWrite(STATUS_LED_PIN, LOW); ledOffAt = 0; }
#endif
}
