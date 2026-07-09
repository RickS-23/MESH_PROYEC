#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IDF_EXPORT="${IDF_EXPORT:-/home/alesky/.espressif/v5.4.4/esp-idf/export.sh}"

if [[ ! -f "$IDF_EXPORT" ]]; then
  echo "No se encontro ESP-IDF export.sh en: $IDF_EXPORT" >&2
  echo "Define IDF_EXPORT=/ruta/a/esp-idf/export.sh y vuelve a intentar." >&2
  exit 1
fi

# Carga idf.py y toolchains sin ensuciar la salida de las tareas.
# shellcheck source=/dev/null
source "$IDF_EXPORT" >/dev/null

usage() {
  cat <<'EOF'
Uso:
  ./idf-linux.sh build <all|ESP32S3_GATEWAY|ESP32_ROUTER|ESP32_LEAF>
  ./idf-linux.sh flash <ESP32S3_GATEWAY|ESP32_ROUTER|ESP32_LEAF> [puerto]
  ./idf-linux.sh monitor <ESP32S3_GATEWAY|ESP32_ROUTER|ESP32_LEAF> [puerto]
  ./idf-linux.sh menuconfig <ESP32S3_GATEWAY|ESP32_ROUTER|ESP32_LEAF>

Puertos por defecto:
  ESP32S3_GATEWAY  /dev/ttyACM0
  ESP32_ROUTER     /dev/ttyUSB1
  ESP32_LEAF       /dev/ttyUSB0
EOF
}

project_target() {
  case "$1" in
    ESP32S3_GATEWAY) echo "esp32s3" ;;
    ESP32_ROUTER|ESP32_LEAF) echo "esp32" ;;
    *) return 1 ;;
  esac
}

project_port() {
  case "$1" in
    ESP32S3_GATEWAY) echo "${ESP32S3_GATEWAY_PORT:-/dev/ttyACM0}" ;;
    ESP32_ROUTER) echo "${ESP32_ROUTER_PORT:-/dev/ttyUSB1}" ;;
    ESP32_LEAF) echo "${ESP32_LEAF_PORT:-/dev/ttyUSB0}" ;;
    *) return 1 ;;
  esac
}

ensure_project() {
  local project="$1"
  if [[ ! -d "$ROOT_DIR/$project" ]]; then
    echo "Proyecto no valido: $project" >&2
    usage >&2
    exit 2
  fi
}

ensure_target() {
  local project="$1"
  local target="$2"
  local sdkconfig="$ROOT_DIR/$project/sdkconfig"

  if [[ ! -f "$sdkconfig" ]] || ! grep -q "^CONFIG_IDF_TARGET=\"$target\"" "$sdkconfig"; then
    idf.py -C "$ROOT_DIR/$project" set-target "$target"
  fi
}

ensure_local_build_dir() {
  local project="$1"
  local project_cache="$ROOT_DIR/$project/build/CMakeCache.txt"
  local bootloader_cache="$ROOT_DIR/$project/build/bootloader/CMakeCache.txt"
  local expected_project="CMAKE_HOME_DIRECTORY:INTERNAL=$ROOT_DIR/$project"
  local expected_bootloader="PROJECT_SOURCE_DIR:PATH=$ROOT_DIR/$project"

  if [[ -f "$project_cache" ]] && ! grep -Fxq "$expected_project" "$project_cache"; then
    echo "Build cache de $project pertenece a otra ruta. Ejecutando fullclean..."
    idf.py -C "$ROOT_DIR/$project" fullclean
  elif [[ -f "$bootloader_cache" ]] && ! grep -Fxq "$expected_bootloader" "$bootloader_cache"; then
    echo "Build cache de $project pertenece a otra ruta. Ejecutando fullclean..."
    idf.py -C "$ROOT_DIR/$project" fullclean
  fi
}

run_project() {
  local action="$1"
  local project="$2"
  local port="${3:-}"
  local target

  ensure_project "$project"
  ensure_local_build_dir "$project"
  target="$(project_target "$project")"
  ensure_target "$project" "$target"

  case "$action" in
    build)
      idf.py -C "$ROOT_DIR/$project" build
      ;;
    flash)
      port="${port:-$(project_port "$project")}"
      idf.py -C "$ROOT_DIR/$project" -p "$port" flash
      ;;
    monitor)
      port="${port:-$(project_port "$project")}"
      idf.py -C "$ROOT_DIR/$project" -p "$port" monitor
      ;;
    menuconfig)
      idf.py -C "$ROOT_DIR/$project" menuconfig
      ;;
    *)
      echo "Accion no valida: $action" >&2
      usage >&2
      exit 2
      ;;
  esac
}

if [[ $# -lt 2 ]]; then
  usage >&2
  exit 2
fi

ACTION="$1"
PROJECT="$2"
PORT="${3:-}"

if [[ "$ACTION" == "build" && "$PROJECT" == "all" ]]; then
  run_project build ESP32S3_GATEWAY
  run_project build ESP32_ROUTER
  run_project build ESP32_LEAF
else
  run_project "$ACTION" "$PROJECT" "$PORT"
fi
