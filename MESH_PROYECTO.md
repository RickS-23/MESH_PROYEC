# Documentacion tecnica del proyecto ESP-WIFI-MESH

Este documento describe la arquitectura real del workspace `MESH_PROYEC`, el rol de cada proyecto de la red mesh, el flujo de tramas, los tiempos configurados, las tecnologias usadas y las consideraciones de desarrollo a nivel de nodo, red y gateway.

## 1. Objetivo del sistema

El proyecto implementa una red IoT basada en `ESP-WIFI-MESH` con tres tipos de nodos:

- `ESP32S3_GATEWAY`: nodo raiz o gateway. Conecta la mesh con la red Wi-Fi externa y publica telemetria por consola serial y MQTT.
- `ESP32_ROUTER`: nodo intermedio. Recibe datos del leaf, toma sus propias mediciones y reenvia la informacion hacia el gateway.
- `ESP32_LEAF`: nodo hoja. Toma mediciones locales y envia la telemetria al router esperado.

El flujo principal es:

```text
ESP32_LEAF -> ESP32_ROUTER -> ESP32S3_GATEWAY -> Serial / MQTT / Dashboard
```

El gateway es el punto central de salida. Los nodos leaf y router no publican directamente por MQTT; usan la red mesh para llegar al gateway.

## 2. Estructura del proyecto

La raiz contiene proyectos ESP-IDF independientes y componentes compartidos:

```text
MESH_PROYEC/
|-- ESP32S3_GATEWAY/
|   |-- main/main.c
|   |-- sdkconfig.defaults
|   `-- CMakeLists.txt
|-- ESP32_ROUTER/
|   |-- main/main.c
|   |-- sdkconfig.defaults
|   `-- CMakeLists.txt
|-- ESP32_LEAF/
|   |-- main/main.c
|   |-- sdkconfig.defaults
|   `-- CMakeLists.txt
|-- MQTT_test_mosquitto/
|   `-- main/main.c
|-- components/
|   |-- config_service/
|   |-- mesh_service/
|   |-- sensor_service/
|   |-- telemetry_service/
|   |-- mqtt_service/
|   `-- serial_console_service/
|-- idf-linux.sh
|-- mosquitto.conf
`-- README.md
```

Cada carpeta `ESP32S3_GATEWAY`, `ESP32_ROUTER` y `ESP32_LEAF` es un proyecto ESP-IDF separado. Cada uno tiene su propio `main.c`, `sdkconfig.defaults` y `CMakeLists.txt`, pero todos reutilizan la carpeta comun `components`.

## 3. Por que existe la carpeta `components`

En ESP-IDF, un componente es un modulo compilable con su propio `CMakeLists.txt`, codigo fuente e interfaces publicas en `include/`. En este proyecto, `components/` existe para evitar duplicar codigo entre gateway, router y leaf.

Los tres proyectos declaran:

```cmake
set(EXTRA_COMPONENT_DIRS "../components")
```

Esto le indica a ESP-IDF que busque componentes fuera del proyecto actual, en la carpeta comun de la raiz. Luego, cada `main` declara solo los componentes que necesita mediante `REQUIRES`.

La metodologia seguida es modular por capas:

- Capa de configuracion: `config_service`.
- Capa de red mesh: `mesh_service`.
- Capa de sensores: `sensor_service`.
- Capa de telemetria: `telemetry_service`.
- Capa de salida MQTT: `mqtt_service`.
- Capa de diagnostico serial: `serial_console_service`.

Esta metodologia permite que cada rol tenga un `main.c` muy corto y que la logica compleja este aislada. El gateway no necesita inicializar sensores ni telemetria de captura; el router y el leaf si. El codigo comun vive una sola vez y se compila para cada firmware segun sus dependencias.

## 4. Proyectos de la mesh

### 4.1 `ESP32S3_GATEWAY`

Archivo principal: `ESP32S3_GATEWAY/main/main.c`.

Secuencia de arranque:

1. Inicializa NVS con `nvs_flash_init()`.
2. Imprime nombre del proyecto y rol.
3. Inicializa `mesh_service_init()`.
4. Espera hasta 30000 ms a que el root obtenga IP con `mesh_service_wait_root_ip(30000)`.
5. Inicializa MQTT con `mqtt_service_init()`.
6. Inicia el panel serial con `serial_console_service_start()`.

El gateway tiene rol `MESH_ROOT`. Su funcion es doble:

- Dentro de la mesh: recibe paquetes P2P enviados por el router.
- Fuera de la mesh: obtiene IP por DHCP en la red Wi-Fi externa y publica por MQTT.

Configuracion por defecto:

```text
CONFIG_MESH_NODE_ROLE=1
CONFIG_MESH_NODE_ID="gateway"
CONFIG_MESH_MQTT_ENABLED=y
CONFIG_MESH_MQTT_URI="mqtt://10.242.103.185:1883"
CONFIG_MESH_MQTT_TOPIC="iotmesh/gateway/telemetry"
```

Consideraciones especiales del gateway:

- Es el unico nodo con MQTT habilitado.
- Usa ESP32-S3 y target `esp32s3`.
- Espera IP antes de arrancar MQTT, pero si no obtiene IP en 30 s, arranca MQTT de todas formas para no bloquear el sistema.
- Publica estado propio del gateway cada periodo de muestra.
- Convierte los JSON recibidos por mesh a payloads MQTT normalizados.
- Si MQTT esta desconectado, la mesh sigue operando; los datos quedan visibles por consola serial.

### 4.2 `ESP32_ROUTER`

Archivo principal: `ESP32_ROUTER/main/main.c`.

Secuencia de arranque:

1. Inicializa NVS.
2. Inicializa la mesh.
3. Inicializa sensores I2C.
4. Inicia servicio de telemetria.
5. Inicia panel serial.

Configuracion por defecto:

```text
CONFIG_MESH_NODE_ROLE=2
CONFIG_MESH_NODE_ID="node1"
CONFIG_MESH_MQTT_ENABLED=n
```

El router no se fija como root ni leaf; en `mesh_service` se configura como `MESH_IDLE`. Esto permite que ESP-WIFI-MESH lo ubique como nodo intermedio dentro de la topologia. Su funcion de aplicacion es:

- Recibir telemetria del leaf.
- Leer sus propios sensores.
- Enviar su propia telemetria al gateway.
- Reenviar la ultima telemetria fresca del leaf al gateway.

El router mantiene un buffer con el ultimo JSON recibido del leaf:

```text
s_last_leaf_json
s_last_leaf_tick
```

Ese dato se considera fresco si su edad es menor o igual a:

```text
CONFIG_MESH_SAMPLE_PERIOD_MS * 4
```

Con el periodo por defecto de 3000 ms, el dato del leaf se considera fresco durante 12000 ms.

### 4.3 `ESP32_LEAF`

Archivo principal: `ESP32_LEAF/main/main.c`.

Secuencia de arranque:

1. Inicializa NVS.
2. Inicializa la mesh.
3. Inicializa sensores I2C.
4. Inicia servicio de telemetria.
5. Inicia panel serial.

Configuracion por defecto:

```text
CONFIG_MESH_NODE_ROLE=3
CONFIG_MESH_NODE_ID="node2"
CONFIG_MESH_MQTT_ENABLED=n
CONFIG_MESH_ROUTER_EXPECTED_MAC="80:f3:da:63:2f:6c"
```

El leaf se configura como `MESH_LEAF`. El objetivo es que envie sus tramas al router esperado y no directamente al gateway. Para eso usa `CONFIG_MESH_ROUTER_EXPECTED_MAC`.

Consideraciones del leaf:

- Antes de arrancar la mesh espera 6000 ms para dar tiempo a que el router se asocie primero al root.
- Si existe una MAC de router esperada, desactiva la autoorganizacion y realiza escaneo manual.
- Busca el AP mesh del router esperado.
- Si se conecta a un padre distinto, programa una desconexion despues de 600 ms para seguir buscando el router correcto.
- Si no se configura `CONFIG_MESH_ROUTER_EXPECTED_MAC`, usa como fallback el padre actual.

Detalle importante: en ESP-WIFI-MESH la MAC AP mesh de un nodo puede ser la MAC base + 1. Por eso el codigo acepta coincidencia contra la MAC configurada y contra la MAC esperada incrementada en el ultimo byte.

## 5. Configuracion comun de red

La configuracion comun esta en `components/config_service/Kconfig`.

Parametros principales:

```text
CONFIG_MESH_PROJECT_NAME="iotmesh_ece"
CONFIG_MESH_WIFI_SSID="AkyledRED"
CONFIG_MESH_WIFI_PASSWORD="12345afk"
CONFIG_MESH_ID="7a:33:44:55:66:77"
CONFIG_MESH_CHANNEL=6
CONFIG_MESH_SAMPLE_PERIOD_MS=3000
CONFIG_MESH_MQTT_URI="mqtt://10.242.103.185:1883"
CONFIG_MESH_MQTT_TOPIC="iotmesh/gateway/telemetry"
```

El `MESH_ID` identifica la red mesh. Todos los nodos deben tener el mismo `MESH_ID` y el mismo canal para formar parte de la misma red.

## 6. Tecnologias usadas

Tecnologias principales:

- ESP-IDF 5.4.4, segun `idf-linux.sh`.
- FreeRTOS para tareas, colas, delays y event groups.
- ESP-WIFI-MESH para red mallada Wi-Fi.
- ESP-MQTT para publicacion MQTT desde el gateway.
- cJSON para construir y parsear tramas JSON.
- I2C driver de ESP-IDF para sensores.
- NVS para inicializacion basica del entorno ESP-IDF.
- Mosquitto como broker MQTT externo.

Sensores contemplados:

- INA219 en direccion I2C `0x40`.
- BMP280/BME280 en direccion `0x76` o `0x77`.

Pines I2C configurados:

```text
SDA = GPIO21
SCL = GPIO22
Frecuencia = 100000 Hz
```

## 7. Tiempos del sistema

Tiempos relevantes del codigo:

| Elemento | Valor | Donde se usa |
| --- | ---: | --- |
| Periodo de telemetria | 3000 ms | `CONFIG_MESH_SAMPLE_PERIOD_MS` |
| Espera inicial del leaf | 6000 ms | Antes de `esp_mesh_start()` en leaf |
| Espera IP del gateway | 30000 ms | Antes de iniciar MQTT |
| Vigencia de dato leaf en router | 12000 ms | `periodo * 4` |
| Vigencia de datos en tabla gateway | 12000 ms | `GATEWAY_STALE_FACTOR=4` |
| Desconexion programada del leaf | 600 ms | Si el padre no es el router esperado |
| Timeout de probe I2C | 40 ms | Escaneo de dispositivos |
| Timeout lectura/escritura I2C | 80 ms | Registros INA219/BMP280 |
| Reescaneo I2C si falta sensor | 10000 ms | Recuperacion de sensores |
| Poll RX router | 1000 ms | Recepcion de leaf en router |
| Cola RX mesh | 12 paquetes | `xQueueCreate(12, ...)` |
| Payload maximo mesh | 1500 bytes | `MESH_SERVICE_MAX_PAYLOAD` |

Con los valores por defecto, cada nodo sensor genera una trama cada 3 s. El gateway tambien refresca su panel serial y publica su estado cada 3 s.

## 8. Flujo de datos entre nodos

### 8.1 Leaf hacia router

El leaf ejecuta `telemetry_leaf_task`.

Cada 3000 ms:

1. Lee sensores con `sensor_service_read()`.
2. Construye JSON con `telemetry_build_sensor_json()`.
3. Valida que el padre sea el router esperado.
4. Envia la trama con `mesh_service_send_to_router()`.

La funcion de envio intenta usar `CONFIG_MESH_ROUTER_EXPECTED_MAC`. Si esta en cero, usa el padre actual como fallback.

### 8.2 Router hacia gateway

El router ejecuta dos tareas:

- `telemetry_router_rx_task`: escucha paquetes del leaf.
- `telemetry_router_tx_task`: envia datos al gateway.

Cada 3000 ms, el router:

1. Lee sus propios sensores.
2. Construye su JSON de router.
3. Envia su JSON al gateway.
4. Si tiene un JSON fresco del leaf, tambien lo envia al gateway.

En el estado actual del codigo, el router envia al gateway tramas separadas:

```text
router_json -> gateway
leaf_json   -> gateway
```

Tambien existe la funcion `telemetry_build_router_bundle_json()`, que puede construir un paquete `router_bundle` con campos `router` y `leaf`, y el gateway sabe interpretarlo. Sin embargo, la tarea actual de transmision del router usa envio separado de router y leaf.

### 8.3 Gateway hacia serial y MQTT

El gateway ejecuta `serial_console_task`.

Cada ciclo:

1. Vacía la cola de recepcion mesh.
2. Parsea cada payload como JSON.
3. Clasifica por campo `role`: `router`, `leaf` o `router_bundle`.
4. Guarda el ultimo payload de router y leaf.
5. Publica cada nodo por MQTT si MQTT esta conectado.
6. Imprime una tabla de estado por consola serial.

El gateway tambien publica su propio estado MQTT con rol `gateway`, que se normaliza como `root`.

## 9. Tramas mesh

Las tramas internas de la mesh son JSON enviados por `esp_mesh_send()` con:

```text
proto = MESH_PROTO_BIN
tos   = MESH_TOS_P2P
flag  = MESH_DATA_P2P
```

Aunque el protocolo se declara como binario, el payload real es texto JSON terminado en `\0`. El tamano maximo esta limitado por:

```text
MESH_SERVICE_MAX_PAYLOAD = 1500 bytes
```

Ejemplo de trama de nodo sensor:

```json
{"project":"iotmesh_ece","node_id":"node2","role":"leaf","seq":1,"timestamp_ms":3000,"uptime_ms":3000,"mesh_layer":2,"parent":"80:f3:da:63:2f:6d","parent_role":"router","connected":true,"root_reachable":true,"node_count":3,"latency_ms":0,"rssi_dbm":-60,"throughput_kbps":0,"packet_loss_pct":0,"range_m":1.12,"reconnection_time_ms":0,"tx_ok":1,"tx_fail":0,"rx_ok":0,"rx_drop":0,"rx_fail":0,"tx_bytes":420,"rx_bytes":0,"free_heap":180000,"status":"ok","temperature_c":25.2,"pressure_hpa":1012.1,"altitude_m":9.5,"voltage_v":5.01,"current_ma":96.9,"avg_current_ma":96.8,"power_mw":480.6,"i2c_device_count":2,"ina219":"yes","bmp280":"yes"}
```

Campos principales:

| Campo | Significado |
| --- | --- |
| `project` | Nombre logico del sistema |
| `node_id` | Identificador del nodo: `gateway`, `node1`, `node2` |
| `role` | Rol: `gateway`, `router`, `leaf`, `router_bundle` |
| `seq` | Contador incremental local |
| `timestamp_ms` | Tiempo desde arranque usando `esp_timer_get_time()/1000` |
| `uptime_ms` | Tiempo de FreeRTOS en ms |
| `mesh_layer` | Capa dentro de la mesh |
| `parent` | MAC o estado del padre |
| `parent_role` | Rol esperado del padre |
| `connected` | Estado de conexion mesh |
| `root_reachable` | Alcance al root segun conexion local |
| `node_count` | Total de nodos reportado por ESP-WIFI-MESH |
| `rssi_dbm` | RSSI del enlace Wi-Fi actual |
| `throughput_kbps` | Estimacion por bytes TX/RX entre ciclos |
| `packet_loss_pct` | Porcentaje basado en `tx_fail / (tx_ok + tx_fail)` |
| `range_m` | Estimacion aproximada por RSSI |
| `reconnection_time_ms` | Duracion de la ultima reconexion |
| `tx_ok`, `tx_fail`, `rx_ok`, `rx_drop`, `rx_fail` | Contadores internos de mesh |
| `free_heap` | Heap libre |
| `temperature_c`, `pressure_hpa`, `altitude_m` | Datos BMP280/BME280 |
| `voltage_v`, `current_ma`, `avg_current_ma`, `power_mw` | Datos INA219 |
| `i2c_device_count` | Dispositivos detectados en bus I2C |
| `ina219`, `bmp280` | Estado de deteccion de sensores |
| `status` | `ok`, `sensor_warning`, `disconnected`, etc. |

## 10. Tramas MQTT

El gateway transforma las tramas mesh a tramas MQTT mas compactas. Los topicos son:

```text
iotmesh/gateway/telemetry
iotmesh/node1/telemetry
iotmesh/node2/telemetry
```

La publicacion usa:

```text
QoS = 1
retain = 0
TLS = no
usuario/password = opcionales, vacios por defecto
```

Ejemplo MQTT normalizado:

```json
{"project":"iotmesh_ece","node_id":"node1","role":"router","seq":10,"timestamp_ms":30000,"mesh_layer":1,"parent":"gateway","latency_ms":0,"rssi_dbm":-55,"throughput_kbps":3.2,"packet_loss_pct":0,"range_m":0.63,"reconnection_time_ms":0,"temperature_c":25.1,"pressure_hpa":1011.8,"current_ma":96.9,"avg_current_ma":96.8,"power_mw":480.6,"status":"ok"}
```

Mapeo de roles hacia MQTT:

| Rol origen | `node_id` MQTT | `role` MQTT | Topico |
| --- | --- | --- | --- |
| gateway/root | `gateway` | `root` | `iotmesh/gateway/telemetry` |
| router | `node1` | `router` | `iotmesh/node1/telemetry` |
| leaf | `node2` | `leaf` | `iotmesh/node2/telemetry` |

## 11. Detalle del gateway

El gateway es el nodo mas importante porque une dos dominios:

- Dominio mesh: trafico P2P entre ESP32.
- Dominio IP externo: red Wi-Fi con DHCP y broker MQTT.

### 11.1 Inicializacion de red

`mesh_service_init()` crea las interfaces mesh con:

```c
esp_netif_create_default_wifi_mesh_netifs(&s_mesh_netif_sta, NULL)
```

Luego inicializa Wi-Fi en modo STA, arranca Wi-Fi, desactiva ahorro de energia con `WIFI_PS_NONE` e inicia ESP-WIFI-MESH.

Cuando el gateway recibe `MESH_EVENT_PARENT_CONNECTED`, arranca DHCP cliente sobre la interfaz STA mesh. Al obtener IP en `IP_EVENT_STA_GOT_IP`, guarda:

```text
ip
gateway
netmask
```

Despues marca `ROOT_HAS_IP_BIT` y llama:

```c
esp_mesh_post_toDS_state(true)
```

Esto informa a la mesh que el camino hacia la red externa esta disponible.

### 11.2 Recepcion mesh

El gateway crea `mesh_rx_task`, que bloquea en:

```c
esp_mesh_recv(...)
```

Cada paquete recibido se copia en una cola FreeRTOS de 12 elementos. Si la cola esta llena, se incrementa `rx_drop` y se descarta el paquete.

### 11.3 Consola serial

El gateway imprime un panel cada 3000 ms con:

- Flujo del nodo.
- Uptime.
- Layer mesh.
- Numero de nodos.
- Padre.
- RSSI.
- Contadores TX/RX.
- Heap libre.
- Estado MQTT.
- Tabla de gateway, router y leaf.

La tabla marca router o leaf como desconectados si no se recibieron datos frescos en 12000 ms.

### 11.4 MQTT

El gateway inicia MQTT despues de esperar IP. Si MQTT falla, el codigo no aborta; registra warning y continua con serial y mesh.

Eventos principales:

- `MQTT_EVENT_CONNECTED`: marca `s_connected=true`.
- `MQTT_EVENT_DISCONNECTED`: marca `s_connected=false`.
- `MQTT_EVENT_ERROR`: registra detalles TLS/socket si existen.

Si no hay conexion MQTT, `mqtt_service_publish_to()` no bloquea la mesh; solo imprime:

```text
MQTT unavailable; payload kept on serial only
```

## 12. Consideraciones a nivel de nodo

### Gateway

- Debe estar cerca del router externo Wi-Fi para mantener DHCP y MQTT estables.
- Debe arrancar antes que router y leaf para facilitar la formacion de topologia.
- Es recomendable monitorear `root got IP` antes de validar MQTT.
- Debe usar el firmware `ESP32S3_GATEWAY`, target `esp32s3`.

### Router

- Debe colocarse fisicamente entre gateway y leaf si se busca probar salto intermedio.
- Debe arrancar despues del gateway y antes del leaf.
- No tiene MQTT; todo lo envia por mesh.
- Si el leaf no llega, revisar que la MAC esperada del router en el leaf sea correcta.

### Leaf

- Depende de `CONFIG_MESH_ROUTER_EXPECTED_MAC` para forzar el camino por router.
- Si se conecta a gateway u otro padre, se desconecta y vuelve a buscar.
- Conviene flashearlo al final, luego de gateway y router.
- Si se deja la MAC esperada en cero, pierde la garantia de pasar por el router.

## 13. Consideraciones a nivel de red

- Todos los nodos deben compartir `CONFIG_MESH_ID`.
- Todos deben usar el mismo canal mesh.
- El gateway tiene `mesh_ap.max_connection=2`; router y leaf usan `max_connection=6`.
- La clave AP interna mesh es `"meshpass"`.
- La red externa configurada es `AkyledRED` con password `12345afk`.
- El broker MQTT por defecto esta en `10.242.103.185:1883`.
- La topologia esperada es de 3 nodos: root, router y leaf.

El sistema mide calidad de red con:

- RSSI.
- Bytes TX/RX.
- Fallos TX.
- Drops por cola llena.
- Tiempo de reconexion.
- Estimacion de throughput.
- Estimacion de distancia por RSSI.

La estimacion de distancia usa:

```text
range_m = 10 ^ ((-59 - RSSI) / 20)
```

Es una aproximacion teorica; no debe tratarse como medicion metrologica exacta.

## 14. Sensores y tolerancia a fallos

`sensor_service` inicializa I2C y escanea el bus. Si falla la configuracion I2C o no hay sensores, el firmware no se detiene. En ese caso la telemetria sigue saliendo con ceros y `status="sensor_warning"`.

Deteccion:

- INA219: direccion `0x40`.
- BMP280/BME280: direccion `0x76` o `0x77`.

Si un sensor falla durante lectura, se marca como no detectado. El sistema reescanea cada 10000 ms para recuperarlo.

## 15. Proyecto `MQTT_test_mosquitto`

`MQTT_test_mosquitto` es un proyecto auxiliar para validar broker MQTT sin usar mesh.

Hace lo siguiente:

1. Se conecta a Wi-Fi `AkyledRED`.
2. Se conecta a `mqtt://10.242.103.185:1883`.
3. Publica cada 3000 ms una trama simulada en `iotmesh/node1/telemetry`.

Sirve para comprobar:

- Que el broker Mosquitto esta accesible.
- Que el dashboard recibe JSON.
- Que el formato MQTT esperado es correcto.
- Que el problema no esta en MQTT antes de probar la mesh completa.

## 16. Compilacion y flasheo

El script `idf-linux.sh` carga ESP-IDF desde:

```text
/home/alesky/.espressif/v5.4.4/esp-idf/export.sh
```

Targets y puertos por defecto:

| Proyecto | Target | Puerto |
| --- | --- | --- |
| `ESP32S3_GATEWAY` | `esp32s3` | `/dev/ttyACM0` |
| `ESP32_ROUTER` | `esp32` | `/dev/ttyUSB1` |
| `ESP32_LEAF` | `esp32` | `/dev/ttyUSB0` |

Comandos:

```bash
./idf-linux.sh build all
./idf-linux.sh flash ESP32S3_GATEWAY
./idf-linux.sh flash ESP32_ROUTER
./idf-linux.sh flash ESP32_LEAF
./idf-linux.sh monitor ESP32S3_GATEWAY
```

Orden recomendado de arranque:

1. Gateway.
2. Router.
3. Leaf.

## 17. Resumen operativo

Con la configuracion actual:

- El leaf `node2` genera telemetria cada 3 s.
- El leaf intenta enviar solo al router con MAC `80:f3:da:63:2f:6c`.
- El router `node1` genera su propia telemetria cada 3 s.
- El router reenvia al gateway su trama y, si esta fresca, la ultima trama del leaf.
- El gateway recibe tramas mesh, actualiza la tabla serial y publica MQTT.
- Los datos vencen visualmente si no se actualizan en 12 s.
- MQTT es una salida desacoplada: si falla, no cae la mesh.

