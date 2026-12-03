# Framework firmware

Two Arduino sketches for ESP32 boards, configured only through header files.

- `gateway/` : mesh root, display and uplink (edit `gateway_config.h`).
- `sensor_node/` : sensor node (edit `node_config.h`).
- `mesh_config.h` exists in both folders and the two copies must be kept identical.
- `secrets.h` (AWS endpoint, Thing name and certificates) is NOT in this repository.
  Create it next to `gateway.ino` before building with `USE_SECURITY 1`.

The code is described in the paper in `../paper/main.tex` (Section III-J, Algorithms 1 to 3).
