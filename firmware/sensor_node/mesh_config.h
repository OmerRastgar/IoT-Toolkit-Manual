#pragma once
// ==========================================================================
//  SHARED by gateway/ and sensor_node/  -  keep both copies IDENTICAL.
// ==========================================================================
#define MESH_PREFIX     "CyberGaarMesh"
#define MESH_PASSWORD   "ChangeMe_Mesh_Pass"
#define MESH_PORT       5555

// ----- Test-run identity (printed in the RUN header of every log) -----
#define RUN_ID          "run001"        // change for every measured run
#define FW_COMMIT       "dev"           // git short hash, e.g. "a1b2c3d"
#define LIB_VERSIONS    "painlessMesh=x.y.z;ArduinoJson=7.x;PubSubClient=2.8"
#define SCHEMA_VERSION  1               // bump when the payload layout changes
