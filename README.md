# ESP-WIFI-MESH TSP

Base modular para tres proyectos ESP-IDF:

- `ESP32S3_GATEWAY`: root/gateway ESP32-S3.
- `ESP32_ROUTER`: router/sensor ESP32.
- `ESP32_LEAF`: leaf/sensor ESP32.

## Arquitectura

Los proyectos consumen componentes compartidos desde `components/`:

- `config_service`: macros Kconfig, rol, Wi-Fi, mesh, MQTT y periodo.
- `mesh_service`: inicializacion ESP-WIFI-MESH, envio/recepcion, eventos y validacion de parent del leaf.
- `sensor_service`: I2C y punto de integracion para INA219/BMP280.
- `telemetry_service`: JSON, lectura de sensores, envio leaf->router y consolidacion router->gateway.
- `mqtt_service`: MQTT opcional y desacoplado; si falla, la mesh sigue funcionando.
- `serial_console_service`: salida JSON cada 3 segundos en el gateway.

ESP-WIFI-MESH no ofrece una forma robusta de fijar el parent del leaf por MAC como contrato duro. Esta base configura el leaf como `MESH_LEAF`, valida el parent actual contra `CONFIG_MESH_ROUTER_EXPECTED_MAC` y mantiene la logica de aplicacion enviando al router esperado cuando esa MAC esta configurada.

## Configuracion

Cada proyecto tiene `sdkconfig.defaults` con:

- `CONFIG_MESH_PROJECT_NAME`: por defecto `iotmesh_ece`.
- `CONFIG_MESH_NODE_ROLE`: `1` gateway, `2` router, `3` leaf.
- `CONFIG_MESH_NODE_ID`: identificador logico.
- `CONFIG_MESH_MQTT_ENABLED`: activo solo en `ESP32S3_GATEWAY`.
- `CONFIG_MESH_MQTT_URI`: broker Mosquitto usado por el gateway.
- `CONFIG_MESH_MQTT_TOPIC`: topico MQTT de respaldo, por defecto `iotmesh/gateway/telemetry`.
- `CONFIG_MESH_ROUTER_EXPECTED_MAC`: pon aqui la MAC mesh/AP del router para validar el parent del leaf y dirigir trafico.

La red externa del gateway queda en Kconfig por defecto:

- SSID: `AkyledRED`
- Password: `12345afk`

## Compilar y flashear

En Linux/VS Code este workspace incluye `idf-linux.sh`, que carga ESP-IDF 5.4.4 y usa los puertos por defecto de cada placa:

| Proyecto | Target | Puerto |
| --- | --- | --- |
| `ESP32S3_GATEWAY` | `esp32s3` | `/dev/ttyACM0` |
| `ESP32_ROUTER` | `esp32` | `/dev/ttyUSB1` |
| `ESP32_LEAF` | `esp32` | `/dev/ttyUSB0` |

Desde la raiz:

```bash
./idf-linux.sh build all
./idf-linux.sh build ESP32S3_GATEWAY
./idf-linux.sh flash ESP32S3_GATEWAY
./idf-linux.sh monitor ESP32S3_GATEWAY
```

Tambien puedes abrir la raiz o cada carpeta de proyecto en VS Code y ejecutar las tareas `ESP-IDF: build ...`, `ESP-IDF: flash ...` y `ESP-IDF: monitor ...`.

Si necesitas cambiar un puerto sin editar archivos:

```bash
./idf-linux.sh flash ESP32_ROUTER /dev/ttyUSB2
ESP32_LEAF_PORT=/dev/ttyUSB3 ./idf-linux.sh monitor ESP32_LEAF
```

## MQTT Mosquitto

El gateway publica en Mosquitto (`mqtt://10.242.103.185:1883`) un JSON plano por nodo en estos topicos:

- `iotmesh/gateway/telemetry`
- `iotmesh/node1/telemetry`
- `iotmesh/node2/telemetry`

El dashboard puede escuchar `iotmesh/+/telemetry`. El esquema del payload es:

```json
{"project":"iotmesh_ece","node_id":"node1","role":"router","seq":1,"timestamp_ms":1000,"mesh_layer":1,"parent":"gateway","latency_ms":0,"rssi_dbm":-60,"throughput_kbps":89.3,"packet_loss_pct":0.7,"range_m":19.0,"reconnection_time_ms":0,"temperature_c":25.0,"pressure_hpa":1012.2,"current_ma":96.9,"avg_current_ma":96.8,"power_mw":480.6,"status":"ok"}
```

Los identificadores publicados son fijos para Node-RED: `gateway` con rol `root`, `node1` con rol `router` y `node2` con rol `leaf`. Si el router reenvia datos del leaf, el gateway publica un mensaje para el router y otro para el leaf. La tabla serial conserva campos extra de diagnostico.

Configura la IP de Mosquitto en `ESP32S3_GATEWAY/sdkconfig` o con `menuconfig`:

```bash
./idf-linux.sh menuconfig ESP32S3_GATEWAY
```

Ruta: `Mesh Project Configuration` -> `MQTT broker URI`.

Desde cada carpeta:

```powershell
idf.py set-target esp32s3
idf.py build flash monitor
```

para `ESP32S3_GATEWAY`.

```powershell
idf.py set-target esp32
idf.py build flash monitor
```

para `ESP32_ROUTER` y `ESP32_LEAF`.

## Pruebas recomendadas

1. Compila y flashea primero con MQTT deshabilitado.
2. Arranca gateway, luego router, luego leaf.
3. Verifica en serial del gateway que aparezca `router_bundle` con campos `router` y `leaf`.
4. Copia la MAC esperada del router en `CONFIG_MESH_ROUTER_EXPECTED_MAC` del leaf y reconstruye.
5. Verifica en Mosquitto con `mosquitto_sub -h 127.0.0.1 -p 1883 -t 'iotmesh/#' -v`.

## Sensores

`sensor_service` deja aislado el punto para drivers INA219/BMP280. Por ahora entrega lecturas sinteticas validas para probar la mesh y el flujo JSON sin bloquear la red si el hardware aun no esta listo.
