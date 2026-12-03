#pragma once
// ==========================================================================
//  GATEWAY CONFIG  -  the ONLY file you edit on the gateway
//  (RUN_ID / FW_COMMIT / LIB_VERSIONS live in mesh_config.h, shared with nodes)
// ==========================================================================

/** PROTOCOL_MODE: how the gateway forwards data upstream
 *  0 = MQTT   (Mosquitto/Node-RED locally AND AWS IoT Core)
 *  1 = HTTP   (POST JSON; Node-RED locally, AWS IoT HTTPS endpoint in cloud)
 *  2 = CoAP   (UDP, local only - no DTLS support in this library) */
#define PROTOCOL_MODE   0

/** USE_SECURITY: 0 = plaintext to your on-prem server
 *                1 = TLS + client certificates to AWS IoT Core (needs secrets.h) */
#define USE_SECURITY    0

// ----- On-prem server (used when USE_SECURITY 0) -----
#define LOCAL_SERVER_IP   "192.168.100.4"
#define LOCAL_MQTT_PORT   1883
#define LOCAL_HTTP_PORT   1880      // Node-RED "http in"; telemetry at /telemetry
#define COAP_PORT         5685

// ----- Topic layout: <TOPIC_PREFIX>/<nodeIdHex>/telemetry -----
#define TOPIC_PREFIX      "cybergaar"

// ==========================================================================
//  METRICS LOGGING
//  Streams (first CSV column = stream name; headers printed as "#H,<stream>,..."):
//    RUN  run header          RX   one row per message received from the mesh
//    FWD  one row per forward attempt (per protocol/destination)
//    EVT  state events        SYS  every SYS_LOG_INTERVAL_MS     TOPO  hop map
// ==========================================================================
#define METRICS_SERIAL      1       // print the streams on Serial (115200)
#define METRICS_SD          0       // also write them to /log_<RUN_ID>.csv on the SD card
#define SYS_LOG_INTERVAL_MS 60000   // free heap, queue depth, nodes, Wi-Fi RSSI ...
#define HOP_REFRESH_MS      2000    // hop depth in RX rows is read from a cache this old (max)
#define USE_MESH_TIME       1       // log mt_rx (painlessMesh time at receipt)

// Clock offset gateway <-> host: POST gateway UTC to Node-RED once per run (stores the difference).
#define CLOCK_PROBE         1
#define CLOCK_PROBE_PATH    "/clock"

// ==========================================================================
//  OFFLINE STORAGE  (decision #4: where readings wait during an outage)
//    0 = RAM queue only (capacity QUEUE_MAX; oldest dropped when full)
//    1 = SD spool /spool.jsonl (capacity SPOOL_MAX_BYTES; FIFO; survives reboot)
// ==========================================================================
#define OFFLINE_STORE       0
#define QUEUE_MAX           16
#define SPOOL_MAX_BYTES     (4UL * 1024UL * 1024UL)

// Also append every forwarded record to /telemetry.jsonl on SD (ML dataset backup)
#define GW_SD_LOGGING       0

// ----- Tuning -----
#define MAX_PAYLOAD         600     // bytes per forwarded record
#define NODE_TIMEOUT_MS     30000   // node disappears from the screen after this
#define RETRY_HOLD_MS       2000    // wait after a failed send
#define COAP_ACK_TIMEOUT_MS 3000
#define NET_DOWN_AFTER_FAILS 3      // consecutive failed forwards = "internet down" event
#define MAX_UI_FIELDS       5       // sensor values shown per node on screen

// ----- Derived (do not edit) -----
#define NEED_SD   (GW_SD_LOGGING || METRICS_SD || (OFFLINE_STORE == 1))
