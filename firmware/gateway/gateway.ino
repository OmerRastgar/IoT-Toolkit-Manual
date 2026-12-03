// ==========================================================
//  CyberGaar GATEWAY (ESP32-3248S035 "CYD") - with metrics logging
//  painlessMesh root -> queue/spool -> MQTT / HTTP / CoAP uplink
//  Edit ONLY gateway_config.h (+ mesh_config.h shared, secrets.h for AWS).
//
//  Log streams (CSV, first column = stream; see "#H" header lines at boot):
//    RUN  run header (once)
//    RX   one row per message received from the mesh
//    FWD  one row per forward attempt
//    EVT  state events (wifi/mqtt/net up-down, spool, flush, boot, clock probe)
//    SYS  every SYS_LOG_INTERVAL_MS      TOPO  hop map snapshot
//  Metrics are computed from these AFTER the run; nothing is computed on the device.
// ==========================================================
#define LGFX_USE_V1
#include "gateway_config.h"
#include "mesh_config.h"
#if USE_SECURITY
  #include "secrets.h"      // THINGNAME, AWS_IOT_ENDPOINT, AWS_CERT_*
#endif
#include <LovyanGFX.hpp>
#include <painlessMesh.h>
#include <WiFiManager.h>
#include <WiFiClientSecure.h>
#include <WiFiClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_system.h>
#include <sys/time.h>
#include <map>
#include <deque>
#include <vector>
#include <time.h>
#include <stdarg.h>

#if PROTOCOL_MODE == 0
  #include <PubSubClient.h>
#elif PROTOCOL_MODE == 1
  #include <HTTPClient.h>
#elif PROTOCOL_MODE == 2
  #include <WiFiUdp.h>
  #include <coap-simple.h>
#else
  #error "PROTOCOL_MODE must be 0, 1 or 2"
#endif
#if USE_SECURITY && PROTOCOL_MODE == 2
  #error "CoAP has no DTLS support here. Use MQTT/HTTP for cloud, or set USE_SECURITY 0."
#endif
#if CLOCK_PROBE && PROTOCOL_MODE != 1
  #include <HTTPClient.h>
#endif
#if NEED_SD
  #include <SPI.h>
  #include <SD.h>
#endif

#if   PROTOCOL_MODE == 0
  const char* PROTO_NAME = "MQTT";
#elif PROTOCOL_MODE == 1
  const char* PROTO_NAME = "HTTP";
#else
  const char* PROTO_NAME = "CoAP";
#endif
const char* DEST_NAME = USE_SECURITY ? "AWS" : "local";

#if USE_SECURITY
  #define MQTT_CLIENT_ID THINGNAME
#else
  #define MQTT_CLIENT_ID "cybergaar-gw"
#endif

// ==========================================
// *** DISPLAY (ESP32-3248S035) ***
// ==========================================
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796  _panel_instance;
  lgfx::Bus_SPI       _bus_instance;
  lgfx::Touch_XPT2046 _touch_instance;
public:
  LGFX(void) {
    { auto cfg = _bus_instance.config(); cfg.spi_host = SPI2_HOST; cfg.spi_mode = 0; cfg.freq_write = 40000000; cfg.pin_sclk = 14; cfg.pin_mosi = 13; cfg.pin_miso = 12; cfg.pin_dc = 2; _bus_instance.config(cfg); _panel_instance.setBus(&_bus_instance); }
    { auto cfg = _panel_instance.config(); cfg.pin_cs = 15; cfg.pin_rst = -1; cfg.panel_width = 320; cfg.panel_height = 480; _panel_instance.config(cfg); }
    { auto cfg = _touch_instance.config(); cfg.x_min = 3900; cfg.x_max = 300; cfg.y_min = 3700; cfg.y_max = 200; cfg.pin_cs = 33; cfg.spi_host = SPI2_HOST; _touch_instance.config(cfg); _panel_instance.setTouch(&_touch_instance); }
    setPanel(&_panel_instance);
  }
};
LGFX lcd;

// ==========================================
// *** GLOBALS ***
// ==========================================
Scheduler    userScheduler;
painlessMesh mesh;
uint32_t     masterID;
int          current_tab = 0;
uint32_t     bootCount = 0;

#if USE_SECURITY
  WiFiClientSecure net;
#else
  WiFiClient net;
#endif
#if PROTOCOL_MODE == 0
  PubSubClient mqtt;
#elif PROTOCOL_MODE == 2
  WiFiUDP udp;
  Coap coap(udp);
#endif

struct NodeProfile {
  String name, label;
  std::vector<std::pair<String, float>> fields;   // first MAX_UI_FIELDS sensor values
  unsigned long lastSeen;
  uint32_t count;
};
struct UplinkItem {
  uint32_t id;          // mesh sender id ("from")
  uint32_t nodeId;      // nodeId copied from the payload
  uint32_t seq;
  uint32_t boot;
  uint8_t  queued;      // 1 = stored instead of sent immediately
  uint8_t  retries;     // failed attempts so far
  uint8_t  amb;         // last failure was a timeout (delivery ambiguous -> possible duplicate)
  char payload[MAX_PAYLOAD];
};

// Mesh callbacks can run on the AsyncTCP task: protect shared data with a mutex.
SemaphoreHandle_t dataMutex, logMutex;
struct Lock {
  Lock()  { xSemaphoreTake(dataMutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(dataMutex); }
};
std::map<uint32_t, NodeProfile> registry;
std::map<uint32_t, int>         hopCache;
std::deque<UplinkItem>          uplinkQueue;
uint32_t backlogPending = 0;     // items waiting that were stored (queued=1)   [dataMutex]
#if GW_SD_LOGGING
std::deque<UplinkItem>          sdQueue;
uint32_t sdWritten = 0;
#endif
#if NEED_SD
bool sdOk = false;
#endif

bool haveRetry = false;
UplinkItem retryItem;

uint32_t sentOk = 0, sentFail = 0, droppedCount = 0, rxTotal = 0, rxMalformed = 0, dupSent = 0;
volatile bool uplinkOnline  = false;
volatile bool uplinkHealthy = false;
bool netDown = false;
uint8_t netFails = 0;
#if PROTOCOL_MODE == 0
uint32_t lastTlsMs = 0;          // TLS+connect time of the latest MQTT connect, reported once
#endif

// ==========================================
// *** LOGGING CORE ***   (ring buffer: safe from any task, printed from loop())
// ==========================================
#define LOG_RING 48
#define LOG_LINE 240
char logRing[LOG_RING][LOG_LINE];
int  logHead = 0, logTail = 0;
uint32_t logDropped = 0;
#if METRICS_SD
File logFile;
#endif

void logf(const char* fmt, ...) {
  char buf[LOG_LINE];
  va_list ap; va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  xSemaphoreTake(logMutex, portMAX_DELAY);
  int next = (logHead + 1) % LOG_RING;
  if (next == logTail) logDropped++;
  else { strcpy(logRing[logHead], buf); logHead = next; }
  xSemaphoreGive(logMutex);
}

void drainLog(int maxLines) {
  for (int i = 0; i < maxLines; i++) {
    char line[LOG_LINE];
    xSemaphoreTake(logMutex, portMAX_DELAY);
    if (logTail == logHead) { xSemaphoreGive(logMutex); break; }
    strcpy(line, logRing[logTail]);
    logTail = (logTail + 1) % LOG_RING;
    xSemaphoreGive(logMutex);
#if METRICS_SERIAL
    Serial.println(line);
#endif
#if METRICS_SD
    if (logFile) logFile.println(line);
#endif
  }
#if METRICS_SD
  static unsigned long lastFlush = 0;
  if (logFile && millis() - lastFlush > 1000) { logFile.flush(); lastFlush = millis(); }
#endif
}

int64_t utcMs() {                                    // 0 until NTP has synced
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  if (tv.tv_sec < 1700000000) return 0;
  return (int64_t)tv.tv_sec * 1000LL + tv.tv_usec / 1000;
}
bool timeValid() { return time(nullptr) > 1700000000; }

void evtf(const char* type, const char* fmt, ...) {
  char d[140];
  va_list ap; va_start(ap, fmt);
  vsnprintf(d, sizeof(d), fmt, ap);
  va_end(ap);
  logf("EVT,%lu,%lld,%s,%s", (unsigned long)millis(), (long long)utcMs(), type, d);
}

const char* resetName(esp_reset_reason_t r) {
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

void backlogAdd(int delta) {
  Lock l;
  if (delta < 0 && backlogPending < (uint32_t)(-delta)) backlogPending = 0;
  else backlogPending += delta;
}

void logFwd(const UplinkItem& it, uint32_t tStart, uint32_t tEnd, const char* result,
            uint32_t bytesOut, uint32_t tlsMs) {
  // FWD,nodeId,seq,proto,dest,t_start,t_end,utc_end,result,retries,bytes_out,tls_ms,queued
  logf("FWD,%lu,%lu,%s,%s,%lu,%lu,%lld,%s,%u,%lu,%lu,%u",
       (unsigned long)it.nodeId, (unsigned long)it.seq, PROTO_NAME, DEST_NAME,
       (unsigned long)tStart, (unsigned long)tEnd, (long long)utcMs(), result,
       (unsigned)it.retries, (unsigned long)bytesOut, (unsigned long)tlsMs, (unsigned)it.queued);
}

// ==========================================
// *** META KEYS (not shown as sensor values on the screen) ***
// ==========================================
bool isMetaKey(const char* k) {
  static const char* M[] = {"type","name","label","seq","up","nodeId","boot","v","ve","ms","mt","sv",
                            "heap","rst","rssi","rd_ms","node","gw","ts","t_gw_rx"};
  for (auto m : M) if (!strcmp(k, m)) return true;
  return false;
}

// ==========================================
// *** MESH RECEIVE ***  (fast: no network or SD I/O here)
// ==========================================
void receivedCallback(uint32_t from, String &msg) {
  uint32_t rxMs = millis();
  int64_t  rxUtc = utcMs();
#if USE_MESH_TIME
  uint32_t mtRx = mesh.getNodeTime();
#else
  uint32_t mtRx = 0;
#endif
  uint32_t bytesIn = msg.length();

  JsonDocument doc;
  bool parseOk = !deserializeJson(doc, msg);
  const char* type = parseOk ? (doc["type"] | "") : "";
  if (parseOk && !strcmp(type, "gw")) return;          // another gateway's hello, ignore

  uint32_t nodeId = parseOk ? (doc["nodeId"] | from) : from;
  uint32_t seq    = parseOk ? (doc["seq"]    | 0u)   : 0;
  uint32_t boot   = parseOk ? (doc["boot"]   | 0u)   : 0;
  int hops = -1;
  { Lock l; auto h = hopCache.find(from); if (h != hopCache.end()) hops = h->second; rxTotal++; if (!parseOk) rxMalformed++; }

  // RX,run_id,fw_commit,rx_utc,rx_ms,from,nodeId,seq,boot,hops,parse_ok,bytes_in,mt_rx
  logf("RX,%s,%s,%lld,%lu,%lu,%lu,%lu,%lu,%d,%d,%lu,%lu",
       RUN_ID, FW_COMMIT, (long long)rxUtc, (unsigned long)rxMs, (unsigned long)from,
       (unsigned long)nodeId, (unsigned long)seq, (unsigned long)boot, hops, parseOk ? 1 : 0,
       (unsigned long)bytesIn, (unsigned long)mtRx);

  if (!parseOk || strcmp(type, "telemetry") != 0) return;

  // 1) numeric sensor fields for the on-screen view (keeps node's field order)
  NodeProfile p;
  p.name  = String(doc["name"]  | "");
  p.label = String(doc["label"] | "");
  for (JsonPair kv : doc.as<JsonObject>()) {
    const char* k = kv.key().c_str();
    if (isMetaKey(k)) continue;
    if (!kv.value().is<float>()) continue;
    if (p.fields.size() < MAX_UI_FIELDS) p.fields.push_back({String(k), kv.value().as<float>()});
  }
  p.lastSeen = rxMs;

  // 2) forward the SAME record, enriched
  doc.remove("type");
  doc["node"] = from;                                   // authoritative id from the mesh
  doc["gw"]   = masterID;
  if (rxUtc) { doc["ts"] = (uint32_t)(rxUtc / 1000); doc["t_gw_rx"] = (int64_t)rxUtc; }

  UplinkItem item;
  item.id = from; item.nodeId = nodeId; item.seq = seq; item.boot = boot;
  item.retries = 0; item.amb = 0;
  item.queued = uplinkHealthy ? 0 : 1;
  size_t n = serializeJson(doc, item.payload, sizeof(item.payload));
  if (n == 0 || n >= sizeof(item.payload)) {
    evtf("payload_too_big", "node=%lu seq=%lu", (unsigned long)nodeId, (unsigned long)seq);
    return;
  }

  bool dropped = false, droppedWasQueued = false;
  {
    Lock l;
    auto it = registry.find(from);
    p.count = (it == registry.end()) ? 1 : it->second.count + 1;
    registry[from] = p;
    if (uplinkQueue.size() >= QUEUE_MAX) {
      droppedWasQueued = uplinkQueue.front().queued;
      uplinkQueue.pop_front(); droppedCount++; dropped = true;
      if (droppedWasQueued && backlogPending) backlogPending--;
    }
    uplinkQueue.push_back(item);
    if (item.queued) backlogPending++;
#if GW_SD_LOGGING
    if (sdQueue.size() < QUEUE_MAX) sdQueue.push_back(item);
#endif
  }
  if (dropped) evtf("queue_drop", "reason=ram_full cap=%d", QUEUE_MAX);
}

void sendHello() { mesh.sendBroadcast("{\"type\":\"gw\"}"); }   // lets nodes unicast to us
Task taskHello(TASK_SECOND * 10, TASK_FOREVER, &sendHello);

// ==========================================
// *** OFFLINE SPOOL (SD) ***
// ==========================================
#if OFFLINE_STORE == 1
#define SPOOL_FILE "/spool.jsonl"
uint32_t spoolReadPos = 0, spoolPending = 0, spoolWriteFail = 0;
uint64_t sdFreeKB() { return (SD.totalBytes() - SD.usedBytes()) / 1024ULL; }

// 0 = stored, 1 = write failure (keep item), 2 = spool full (item dropped)
int spoolAppend(const UplinkItem& it) {
  uint32_t t0 = millis();
  int rc = 1;
  File f = SD.open(SPOOL_FILE, FILE_APPEND);
  if (f) {
    if (f.size() >= SPOOL_MAX_BYTES) rc = 2;
    else if (f.println(it.payload) > 0) rc = 0;
    f.close();
  }
  uint32_t dt = millis() - t0;
  size_t qd; { Lock l; qd = uplinkQueue.size(); }
  if (rc == 0) spoolPending++;
  else if (rc == 1) spoolWriteFail++;
  evtf("spool_write", "ms=%lu ok=%d full=%d qdepth=%u spool=%lu free_kb=%llu",
       (unsigned long)dt, rc == 0, rc == 2, (unsigned)qd, (unsigned long)spoolPending,
       (unsigned long long)sdFreeKB());
  return rc;
}

bool spoolReadNext(UplinkItem& it) {
  File f = SD.open(SPOOL_FILE, FILE_READ);
  if (!f) { spoolPending = 0; return false; }
  f.seek(spoolReadPos);
  String line = f.readStringUntil('\n');
  spoolReadPos = f.position();
  f.close();
  if (spoolPending) spoolPending--;
  if (spoolPending == 0) { SD.remove(SPOOL_FILE); spoolReadPos = 0; }
  line.trim();
  if (line.length() == 0 || line.length() >= sizeof(it.payload)) return false;
  JsonDocument d;
  if (deserializeJson(d, line)) return false;
  it.id = d["node"] | 0u;
  it.nodeId = d["nodeId"] | it.id;
  it.seq = d["seq"] | 0u;
  it.boot = d["boot"] | 0u;
  it.queued = 1; it.retries = 0; it.amb = 0;
  strcpy(it.payload, line.c_str());
  return true;
}

void spoolRecount() {                                   // after a reboot with data still on the card
  spoolPending = 0; spoolReadPos = 0;
  File f = SD.open(SPOOL_FILE, FILE_READ);
  if (!f) return;
  while (f.available()) { if (f.readStringUntil('\n').length() > 2) spoolPending++; }
  f.close();
  if (spoolPending) { backlogAdd(spoolPending); evtf("spool_recovered", "pending=%lu", (unsigned long)spoolPending); }
}

// Move RAM-queue items to SD while the uplink is unhealthy (or the spool still holds older items: FIFO).
void spillToSD() {
  if (!sdOk) return;
  if (uplinkHealthy && spoolPending == 0) return;
  for (int i = 0; i < 3; i++) {
    UplinkItem it;
    { Lock l; if (uplinkQueue.empty()) return; it = uplinkQueue.front(); uplinkQueue.pop_front(); }
    if (!it.queued) { it.queued = 1; backlogAdd(1); }
    int rc = spoolAppend(it);
    if (rc == 1) { Lock l; uplinkQueue.push_front(it); return; }      // retry later
    if (rc == 2) { droppedCount++; backlogAdd(-1); evtf("queue_drop", "reason=spool_full"); }
  }
}
#endif

// ==========================================
// *** UPLINK ***
// ==========================================
void topicFor(uint32_t id, char* buf, size_t n) {
  snprintf(buf, n, "%s/%08lX/telemetry", TOPIC_PREFIX, (unsigned long)id);
}
bool uplinkUp() { return (uint32_t)mesh.getStationIP() != 0; }

void noteSendResult(bool ok) {
  if (ok) {
    netFails = 0;
    if (netDown) { netDown = false; evtf("net_up", "after_ok_send"); }
  } else {
    if (netFails < 255) netFails++;
    if (!netDown && netFails >= NET_DOWN_AFTER_FAILS) { netDown = true; evtf("net_down", "fails=%u", netFails); }
  }
}

#if PROTOCOL_MODE == 2
struct CoapPending { bool used; uint16_t msgid; uint32_t tStart; UplinkItem it; };
CoapPending coapPend[8];
void coapResponseCallback(CoapPacket &packet, IPAddress ip, int port) {
  uint32_t now = millis();
  for (auto &p : coapPend) {
    if (!p.used || p.msgid != packet.messageid) continue;
    char res[12];
    snprintf(res, sizeof(res), "%d.%02d", packet.code >> 5, packet.code & 0x1F);   // e.g. 2.04
    logFwd(p.it, p.tStart, now, res, strlen(p.it.payload), 0);
    p.used = false;
    noteSendResult(true);
    return;
  }
}
void coapSweep() {
  uint32_t now = millis();
  for (auto &p : coapPend) {
    if (p.used && now - p.tStart > COAP_ACK_TIMEOUT_MS) {
      logFwd(p.it, p.tStart, now, "timeout", strlen(p.it.payload), 0);
      p.used = false;
      noteSendResult(false);
    }
  }
}
#endif

// One forward attempt. Logs its own FWD row (CoAP logs it when the ACK/timeout arrives).
bool attemptSend(UplinkItem& it) {
  char topic[64];
  topicFor(it.id, topic, sizeof(topic));
  uint32_t tStart = millis();
  uint32_t bytes = strlen(it.payload);
  char res[16] = "fail";
  bool ok = false;
  uint32_t tls = 0;

#if PROTOCOL_MODE == 0
  if (!mqtt.connected()) {
    strcpy(res, "no_conn");
  } else {
    ok = mqtt.publish(topic, it.payload);               // QoS 0: no PUBACK, result = publish return
    strcpy(res, ok ? "ok" : "fail");
    tls = lastTlsMs; lastTlsMs = 0;                     // handshake time reported on first publish after connect
  }

#elif PROTOCOL_MODE == 1
  HTTPClient http;
  http.setTimeout(3000);
  bool connected = true;
  #if USE_SECURITY
    net.stop();                                         // force a fresh TLS handshake, measure it
    uint32_t tc = millis();
    connected = net.connect(AWS_IOT_ENDPOINT, 8443);
    tls = millis() - tc;
    if (!connected) strcpy(res, "tls_fail");
    String url = String("https://") + AWS_IOT_ENDPOINT + ":8443/topics/" + topic + "?qos=1";
  #else
    String url = String("http://") + LOCAL_SERVER_IP + ":" + String(LOCAL_HTTP_PORT) + "/telemetry";
  #endif
  if (connected && http.begin(net, url)) {
    http.addHeader("Content-Type", "application/json");
    int code = http.POST((uint8_t*)it.payload, bytes);
    http.end();
    if (code == -11) strcpy(res, "timeout");
    else snprintf(res, sizeof(res), "%d", code);
    ok = code >= 200 && code < 300;
  }
  net.stop();

#else  // CoAP
  IPAddress ip;
  if (!ip.fromString(LOCAL_SERVER_IP)) { strcpy(res, "bad_ip"); }
  else {
    uint16_t id = coap.put(ip, COAP_PORT, "telemetry", it.payload, bytes);   // confirmable
    if (id > 0) {
      for (auto &p : coapPend) {
        if (!p.used) { p.used = true; p.msgid = id; p.tStart = tStart; p.it = it; break; }
      }
      return true;                                      // FWD row is written on ACK / timeout
    }
    strcpy(res, "send_err");
  }
#endif

  logFwd(it, tStart, millis(), res, bytes, tls);
  if (!strcmp(res, "timeout")) it.amb = 1;
  noteSendResult(ok);
  return ok;
}

bool nextItem(UplinkItem& it) {
  if (haveRetry) { it = retryItem; haveRetry = false; return true; }
#if OFFLINE_STORE == 1
  if (spoolPending > 0) return spoolReadNext(it);       // drain older stored items first (FIFO)
#endif
  Lock l;
  if (uplinkQueue.empty()) return false;
  it = uplinkQueue.front();
  uplinkQueue.pop_front();
  return true;
}

// ----- flush bookkeeping -----
bool flushing = false;
uint32_t flushStartMs = 0, flushUploaded = 0, flushDup = 0, flushOoo = 0;
std::map<uint32_t, uint32_t> lastSeqSent;               // per node, to detect out-of-order uploads

void updateHealth() {
  static bool lastWifi = false;
  bool wifi = uplinkUp();
  if (wifi != lastWifi) { evtf(wifi ? "wifi_up" : "wifi_down", "rssi=%d", WiFi.RSSI()); lastWifi = wifi; }
  uplinkOnline = wifi;
#if PROTOCOL_MODE == 0
  static bool lastMq = false;
  bool mq = mqtt.connected();
  if (mq != lastMq) {
    if (mq) evtf("mqtt_connected", "tls_ms=%lu", (unsigned long)lastTlsMs);
    else    evtf("mqtt_disconnect", "rc=%d", mqtt.state());
    lastMq = mq;
  }
  uplinkHealthy = wifi && mq && !netDown;
#else
  uplinkHealthy = wifi && !netDown;
#endif
}

// One item per call so mesh.update() keeps running.
void pumpUplink() {
  static bool ntpStarted = false;
  static unsigned long holdUntil = 0;

  if (!uplinkOnline) return;
  if (!ntpStarted) { configTime(0, 0, "pool.ntp.org", "time.nist.gov"); ntpStarted = true; }
#if USE_SECURITY
  if (!timeValid()) return;                             // TLS needs real time (non-blocking wait)
#endif

#if PROTOCOL_MODE == 0
  static unsigned long lastTry = 0;
  if (!mqtt.connected()) {
    if (millis() - lastTry < 5000) return;
    lastTry = millis();
    uint32_t t0 = millis();
    bool ok = mqtt.connect(MQTT_CLIENT_ID);
    uint32_t dt = millis() - t0;
    if (!ok) { evtf("mqtt_connect_fail", "rc=%d ms=%lu", mqtt.state(), (unsigned long)dt); return; }
    lastTlsMs = USE_SECURITY ? dt : 0;                  // TCP+TLS+MQTT connect time (AWS only)
    return;                                             // updateHealth() logs "mqtt_connected"
  }
  mqtt.loop();
#elif PROTOCOL_MODE == 2
  coap.loop();
  coapSweep();
#endif

  if ((long)(millis() - holdUntil) < 0) return;

  UplinkItem item;
  if (!nextItem(item)) return;

  if (item.queued && !flushing) {
    flushing = true; flushStartMs = millis(); flushUploaded = flushDup = flushOoo = 0;
    uint32_t bp; { Lock l; bp = backlogPending; }
    evtf("flush_start", "backlog=%lu", (unsigned long)bp);
  }

  bool ok = attemptSend(item);
  if (ok) {
    sentOk++;
    if (item.amb) dupSent++;
    auto ls = lastSeqSent.find(item.nodeId);
    bool ooo = (ls != lastSeqSent.end() && item.seq < ls->second);
    lastSeqSent[item.nodeId] = item.seq;
    if (item.queued) {
      backlogAdd(-1);
      flushUploaded++;
      if (item.amb) flushDup++;
      if (ooo) flushOoo++;
      uint32_t bp; { Lock l; bp = backlogPending; }
      if (flushing && bp == 0) {
        evtf("flush_end", "uploaded=%lu dup_possible=%lu out_of_order=%lu dur_ms=%lu order=fifo",
             (unsigned long)flushUploaded, (unsigned long)flushDup, (unsigned long)flushOoo,
             (unsigned long)(millis() - flushStartMs));
        flushing = false;
      }
    }
  } else {
    sentFail++;
    item.retries++;
    retryItem = item; haveRetry = true;
    holdUntil = millis() + RETRY_HOLD_MS;
  }
}

#if GW_SD_LOGGING
void pumpSD() {
  if (!sdOk) return;
  UplinkItem it;
  { Lock l; if (sdQueue.empty()) return; it = sdQueue.front(); sdQueue.pop_front(); }
  File f = SD.open("/telemetry.jsonl", FILE_APPEND);
  if (f) { f.println(it.payload); f.close(); sdWritten++; }
}
#endif

// ==========================================
// *** CLOCK PROBE: gateway UTC -> Node-RED, once per run ***
// ==========================================
void maybeClockProbe() {
#if CLOCK_PROBE
  static uint8_t tries = 0;
  static bool done = false;
  static unsigned long nextTry = 0;
  if (done || tries >= 3 || !uplinkOnline || !timeValid() || millis() < nextTry) return;
  tries++; nextTry = millis() + 10000;
  WiFiClient c;
  HTTPClient http;
  http.setTimeout(2000);
  String url = String("http://") + LOCAL_SERVER_IP + ":" + String(LOCAL_HTTP_PORT) + CLOCK_PROBE_PATH;
  uint32_t t0 = millis();
  int64_t u0 = utcMs();
  int code = -1;
  if (http.begin(c, url)) {
    http.addHeader("Content-Type", "application/json");
    char body[96];
    snprintf(body, sizeof(body), "{\"run_id\":\"%s\",\"gw_utc_ms\":%lld}", RUN_ID, (long long)u0);
    code = http.POST(String(body));
    http.end();
  }
  evtf("clock_probe", "gw_utc_ms=%lld rtt_ms=%lu http=%d try=%u", (long long)u0,
       (unsigned long)(millis() - t0), code, tries);
  if (code >= 200 && code < 300) done = true;
#endif
}

// ==========================================
// *** TOPOLOGY / HOP COUNT ***
// ==========================================
void walkTopo(JsonObject node, int depth, std::map<uint32_t, int>& hops) {
  JsonArray subs = node["subs"];
  if (!subs) return;
  for (JsonObject sub : subs) {
    uint32_t id = sub["nodeId"];
    hops[id] = depth + 1;
    walkTopo(sub, depth + 1, hops);
  }
}
std::map<uint32_t, int> buildHopMap() {
  std::map<uint32_t, int> hops;
  String topo = mesh.subConnectionJson();
  JsonDocument doc;
  if (deserializeJson(doc, topo)) return hops;
  walkTopo(doc.as<JsonObject>(), 0, hops);
  return hops;
}
void refreshHops() {                                     // RX rows read hop depth from this cache
  static unsigned long last = 0;
  if (millis() - last < HOP_REFRESH_MS) return;
  last = millis();
  auto m = buildHopMap();
  Lock l;
  hopCache = m;
}

// ==========================================
// *** PERIODIC SYS + TOPO ROWS ***
// ==========================================
void logSys() {
  static unsigned long last = 0;
  if (millis() - last < SYS_LOG_INTERVAL_MS) return;
  last = millis();
  size_t q, nodes; uint32_t bp;
  { Lock l; q = uplinkQueue.size() + (haveRetry ? 1 : 0); nodes = registry.size(); bp = backlogPending; }
#if OFFLINE_STORE == 1
  uint32_t sp = spoolPending;
#else
  uint32_t sp = 0;
#endif
  // SYS,ms,utc,free_heap,min_heap,qdepth,spool_pending,backlog,nodes,wifi_rssi,sent_ok,sent_fail,dropped,rx_total,rx_malformed,dup_possible,log_dropped
  logf("SYS,%lu,%lld,%u,%u,%u,%lu,%lu,%u,%d,%lu,%lu,%lu,%lu,%lu,%lu,%lu",
       (unsigned long)millis(), (long long)utcMs(), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
       (unsigned)q, (unsigned long)sp, (unsigned long)bp, (unsigned)nodes, WiFi.RSSI(),
       (unsigned long)sentOk, (unsigned long)sentFail, (unsigned long)droppedCount,
       (unsigned long)rxTotal, (unsigned long)rxMalformed, (unsigned long)dupSent, (unsigned long)logDropped);

  // TOPO,ms,utc,<nodeIdHex>:<hops>;...   (compact; hop 1 = direct to gateway)
  char topo[LOG_LINE - 40];
  int n = 0;
  topo[0] = 0;
  { Lock l;
    for (auto &kv : hopCache) {
      n += snprintf(topo + n, sizeof(topo) - n, "%lX:%d;", (unsigned long)kv.first, kv.second);
      if (n >= (int)sizeof(topo) - 16) break;
    } }
  logf("TOPO,%lu,%lld,%s", (unsigned long)millis(), (long long)utcMs(), topo);
}

// ==========================================
// *** UI ***
// ==========================================
void drawHeaders() {
  lcd.setTextDatum(top_left);
  lcd.fillRect(0, 0, 480, 45, TFT_BLACK);
  lcd.setTextColor(TFT_WHITE, TFT_BLACK); lcd.setTextSize(2);
  lcd.drawString(current_tab == 0 ? "> ACTIVE GRID" : "  ACTIVE GRID", 20, 15);
  lcd.drawString(current_tab == 1 ? "> HUB SYSTEM"  : "  HUB SYSTEM", 260, 15);
  lcd.drawFastHLine(0, 45, 480, TFT_CYAN);
}

void fmtField(char* out, size_t n, const String& key, float v, int maxChars) {
  char val[14];
  snprintf(val, sizeof(val), fabsf(v) >= 100 ? "%.0f" : "%.1f", v);
  int keyMax = maxChars - (int)strlen(val) - 1;
  if (keyMax < 1) keyMax = 1;
  snprintf(out, n, "%.*s %s", keyMax, key.c_str(), val);
}

void drawActiveSensors() {
  std::map<uint32_t, NodeProfile> snap;
  std::map<uint32_t, int> hops;
  { Lock l; snap = registry; hops = hopCache; }

  lcd.fillRect(0, 46, 480, 274, TFT_BLACK);

  if (snap.empty()) {
    lcd.setTextDatum(middle_center);
    lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
    lcd.setTextSize(2);
    lcd.drawString("WAITING FOR SENSORS...", 240, 180);
    lcd.setTextDatum(top_left);
    return;
  }

  int cols = (snap.size() > 4) ? 4 : (int)snap.size();
  int colWidth = 480 / cols;
  int maxChars = colWidth / 12;
  int index = 0;
  char line[40];

  for (auto const& kv : snap) {
    if (index >= cols) break;
    uint32_t id = kv.first;
    const NodeProfile& d = kv.second;
    int startX = index * colWidth;
    int cx = startX + colWidth / 2;

    if (index > 0) lcd.drawFastVLine(startX, 50, 260, TFT_DARKGREY);
    lcd.setTextDatum(top_center);
    lcd.setTextSize(2);

    lcd.setTextColor(TFT_CYAN, TFT_BLACK);
    String idHex = String(id, HEX);
    snprintf(line, sizeof(line), "%.*s", maxChars, d.name.length() ? d.name.c_str() : idHex.c_str());
    lcd.drawString(line, cx, 52);

    lcd.setTextColor(TFT_MAGENTA, TFT_BLACK);
    snprintf(line, sizeof(line), "%.*s", maxChars, d.label.c_str());
    lcd.drawString(line, cx, 72);

    lcd.setTextColor(TFT_YELLOW, TFT_BLACK);
    int y = 100;
    for (auto const& f : d.fields) {
      fmtField(line, sizeof(line), f.first, f.second, maxChars);
      lcd.drawString(line, cx, y);
      y += 24;
    }

    unsigned long secAgo = (millis() - d.lastSeen) / 1000;
    if (secAgo < 10) { lcd.setTextColor(TFT_GREEN, TFT_BLACK); snprintf(line, sizeof(line), "LIVE %lus", secAgo); }
    else             { lcd.setTextColor(TFT_RED,   TFT_BLACK); snprintf(line, sizeof(line), "LATE %lus", secAgo); }
    lcd.drawString(line, cx, 232);

    auto h = hops.find(id);
    int hopCount = (h == hops.end()) ? -1 : h->second;
    if (hopCount == 1)      { lcd.setTextColor(TFT_GREEN,   TFT_BLACK); lcd.drawString("HOP:1", cx, 258); }
    else if (hopCount == 2) { lcd.setTextColor(TFT_ORANGE,  TFT_BLACK); lcd.drawString("HOP:2", cx, 258); }
    else if (hopCount > 2)  { lcd.setTextColor(TFT_MAGENTA, TFT_BLACK); lcd.drawString("HOP:" + String(hopCount), cx, 258); }
    else                    { lcd.setTextColor(TFT_DARKGREY,TFT_BLACK); lcd.drawString("HOP:?", cx, 258); }

    index++;
  }
  lcd.setTextDatum(top_left);
}

void sysRow(int y, const char* fmt, ...) {
  char tmp[48], buf[48];
  va_list ap; va_start(ap, fmt);
  vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  snprintf(buf, sizeof(buf), "%-30s", tmp);
  lcd.drawString(buf, 20, y);
}

void drawSystemTab(bool full) {
  lcd.setTextDatum(top_left);
  if (full) lcd.fillRect(0, 46, 480, 274, TFT_NAVY);
  lcd.setTextSize(2);
  lcd.setTextColor(TFT_WHITE, TFT_NAVY);

  size_t q, n;
  { Lock l; q = uplinkQueue.size(); n = registry.size(); }

  sysRow(56,  "RUN     : %s", RUN_ID);
  sysRow(78,  "HUB ID  : %lX", (unsigned long)masterID);
  sysRow(100, "NODES   : %u seen / %u mesh", (unsigned)n, (unsigned)mesh.getNodeList().size());
  sysRow(122, "UPLINK  : %s %s %s", PROTO_NAME, DEST_NAME, uplinkHealthy ? "OK" : (uplinkOnline ? "DEGRADED" : "OFFLINE"));
  sysRow(144, "QUEUE   : %u/%u", (unsigned)q, (unsigned)QUEUE_MAX);
  sysRow(166, "SENT/ERR: %lu/%lu", (unsigned long)sentOk, (unsigned long)sentFail);
  sysRow(188, "RX/BAD  : %lu/%lu", (unsigned long)rxTotal, (unsigned long)rxMalformed);
  sysRow(210, "DROPPED : %lu  LOGDROP %lu", (unsigned long)droppedCount, (unsigned long)logDropped);
#if OFFLINE_STORE == 1
  sysRow(232, "SPOOL   : %lu pending %s", (unsigned long)spoolPending, sdOk ? "" : "(NO SD)");
#endif

  if (full) {
    lcd.fillRect(20, 258, 260, 46, TFT_ORANGE);
    lcd.setTextColor(TFT_BLACK, TFT_ORANGE);
    lcd.drawString("OPTIMIZE MESH ROUTING", 35, 272);
  }
}

// ==========================================
// *** SETUP / LOOP ***
// ==========================================
void printHeaders() {
  logf("#H,RUN,run_id,fw_commit,lib_versions,schema,proto,dest,gw_node,boot,rst,queue_store,queue_cap,mesh_time");
  logf("#H,RX,run_id,fw_commit,rx_utc_ms,rx_ms,from,nodeId,seq,boot,hops,parse_ok,bytes_in,mt_rx");
  logf("#H,FWD,nodeId,seq,proto,dest,t_start_ms,t_end_ms,utc_end_ms,result,retries,bytes_out,tls_ms,queued");
  logf("#H,EVT,ms,utc_ms,type,detail");
  logf("#H,SYS,ms,utc_ms,free_heap,min_heap,qdepth,spool_pending,backlog,nodes,wifi_rssi,sent_ok,sent_fail,dropped,rx_total,rx_malformed,dup_possible,log_dropped");
  logf("#H,TOPO,ms,utc_ms,nodeIdHex:hops;...");
}

void setup() {
  Serial.begin(115200);
  dataMutex = xSemaphoreCreateMutex();
  logMutex  = xSemaphoreCreateMutex();
  esp_reset_reason_t rr = esp_reset_reason();

  Preferences prefs;
  prefs.begin("cg", false);
  bootCount = prefs.getUInt("boot", 0) + 1;
  prefs.putUInt("boot", bootCount);
  prefs.end();

  pinMode(27, OUTPUT); digitalWrite(27, HIGH);
  lcd.init(); lcd.setRotation(1);
  lcd.fillScreen(TFT_BLACK);
  lcd.setTextColor(TFT_WHITE, TFT_BLACK); lcd.setTextSize(2);
  lcd.drawString("Connecting WiFi...", 20, 20);
  lcd.drawString("First boot? Join AP:", 20, 60);
  lcd.drawString("CyberGaar_GW_AP", 20, 90);

#if NEED_SD
  static SPIClass sdSPI(VSPI);
  sdSPI.begin(18, 19, 23, 5);
  sdOk = SD.begin(5, sdSPI);
  Serial.printf("SD card: %s\n", sdOk ? "OK" : "not found");
#endif
#if METRICS_SD
  if (sdOk) {
    char fn[48];
    snprintf(fn, sizeof(fn), "/log_%s.csv", RUN_ID);
    logFile = SD.open(fn, FILE_APPEND);
  }
#endif

  // 1) WiFiManager obtains/stores router credentials (captive portal on first boot)
  WiFiManager wm;
  wm.setConfigPortalTimeout(180);
  if (!wm.autoConnect("CyberGaar_GW_AP")) ESP.restart();
  String routerSsid = WiFi.SSID();
  String routerPass = WiFi.psk();
  uint8_t routerCh  = WiFi.channel();

  // 2) Hand WiFi to painlessMesh; the mesh runs on the router's channel
  WiFi.disconnect(true);
  mesh.setDebugMsgTypes(ERROR | STARTUP);
  mesh.init(MESH_PREFIX, MESH_PASSWORD, &userScheduler, MESH_PORT, WIFI_AP_STA, routerCh);
  mesh.stationManual(routerSsid, routerPass);
  mesh.setHostname("CyberGaarGW");
  mesh.setRoot(true);
  mesh.setContainsRoot(true);
  mesh.onReceive(&receivedCallback);
  mesh.onChangedConnections([]() { evtf("mesh_change", "nodes=%u", (unsigned)mesh.getNodeList().size()); });
  masterID = mesh.getNodeId();

  userScheduler.addTask(taskHello);
  taskHello.enable();

  // 3) Uplink client setup
#if USE_SECURITY
  net.setCACert(AWS_CERT_CA);
  net.setCertificate(AWS_CERT_CRT);
  net.setPrivateKey(AWS_CERT_PRIVATE);
#endif
#if PROTOCOL_MODE == 0
  mqtt.setClient(net);
  #if USE_SECURITY
    mqtt.setServer(AWS_IOT_ENDPOINT, 8883);
  #else
    mqtt.setServer(LOCAL_SERVER_IP, LOCAL_MQTT_PORT);
  #endif
  mqtt.setBufferSize(MAX_PAYLOAD + 128);
  mqtt.setKeepAlive(30);
#elif PROTOCOL_MODE == 2
  coap.response(coapResponseCallback);
  coap.start();
#endif

  // 4) Run header + stream headers, boot event
  printHeaders();
  logf("RUN,%s,%s,%s,%d,%s,%s,%lX,%lu,%s,%s,%d,%d",
       RUN_ID, FW_COMMIT, LIB_VERSIONS, SCHEMA_VERSION, PROTO_NAME, DEST_NAME,
       (unsigned long)masterID, (unsigned long)bootCount, resetName(rr),
       OFFLINE_STORE == 1 ? "sd" : "ram", QUEUE_MAX, USE_MESH_TIME);
  evtf("boot", "rst=%s boot=%lu uptime_ms=%lu heap_min=%u", resetName(rr), (unsigned long)bootCount,
       (unsigned long)millis(), (unsigned)ESP.getMinFreeHeap());
#if OFFLINE_STORE == 1
  if (sdOk) spoolRecount();
  else evtf("spool_error", "no_sd_card");
#endif
  drainLog(LOG_RING);

  lcd.fillScreen(TFT_BLACK);
  drawHeaders();
  drawActiveSensors();
}

void loop() {
  mesh.update();
  updateHealth();
  refreshHops();
#if OFFLINE_STORE == 1
  spillToSD();
#endif
  pumpUplink();
  maybeClockProbe();
#if GW_SD_LOGGING
  pumpSD();
#endif
  logSys();
  drainLog(8);

  {
    Lock l;
    for (auto it = registry.begin(); it != registry.end(); ) {
      if (millis() - it->second.lastSeen > NODE_TIMEOUT_MS) it = registry.erase(it);
      else ++it;
    }
  }

  static unsigned long lastTouch = 0;
  uint16_t x, y;
  if (lcd.getTouch(&x, &y) && millis() - lastTouch > 300) {
    lastTouch = millis();
    if (y < 50) {
      current_tab = (x < 240) ? 0 : 1;
      drawHeaders();
      if (current_tab == 1) drawSystemTab(true);
      else drawActiveSensors();
    } else if (current_tab == 1 && y > 258 && x < 290) {
      evtf("mesh_rebuild", "user_request");
      drainLog(LOG_RING);
      lcd.fillScreen(TFT_ORANGE);
      lcd.setTextColor(TFT_BLACK, TFT_ORANGE);
      lcd.setTextDatum(middle_center);
      lcd.drawString("SEVERING LINKS...", 240, 140);
      lcd.drawString("FORCING TOPOLOGY REBUILD", 240, 180);
      delay(1500);
      ESP.restart();    // clears routing cache (RAM-queued records are lost; SD spool survives)
    }
  }

  static unsigned long lastUI = 0;
  if (millis() - lastUI > 1500) {
    lastUI = millis();
    if (current_tab == 0) drawActiveSensors();
    else drawSystemTab(false);
  }
}
