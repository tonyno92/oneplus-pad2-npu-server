#!/usr/bin/env bash
# ==========================================================
# Ambiente condiviso QNN / QAIRT / NDK / ADB
# Supporta automaticamente sia il layout attuale sia quello
# riorganizzato (src/, configs/, third_party/, build/, tests/)
# ==========================================================

# Evita doppia inclusione se gia' caricato nello stesso shell
if [[ -n "${_NPU_ENV_LOADED:-}" ]]; then
    return 0 2>/dev/null || exit 0
fi
_NPU_ENV_LOADED=1

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WS="${WS:-$(cd "$SCRIPT_DIR/.." && pwd)}"

QAIRT_VERSION="${QAIRT_VERSION:-2.50.0.260828}"
QAIRT_SDK="${QAIRT_SDK:-$WS/qairt/$QAIRT_VERSION}"
NDK_DIR="${NDK_DIR:-$WS/ndk}"
DEVICE_DIR="${DEVICE_DIR:-/data/local/tmp/npu_llm}"

# Rete & API target (sovrascrivibili via env)
PAD_IP="${PAD_IP:-192.168.10.167}"
PAD_PORT="${PAD_PORT:-8080}"
MODEL_ID="${MODEL_ID:-qwen3-4b-instruct-2507-npu}"

# Risoluzione automatica percorsi (nuovo layout -> fallback layout attuale)
if [[ -f "$WS/src/npu-openai-server.cpp" ]]; then
    SOURCE="${SOURCE:-$WS/src/npu-openai-server.cpp}"
else
    SOURCE="${SOURCE:-$WS/npu-openai-server/npu-openai-server.cpp}"
fi

if [[ -d "$WS/third_party" ]]; then
    THIRD_PARTY_DIR="${THIRD_PARTY_DIR:-$WS/third_party}"
else
    THIRD_PARTY_DIR="${THIRD_PARTY_DIR:-$WS/npu-openai-server/third_party}"
fi

if [[ -d "$WS/src" ]]; then
    BUILD_DIR="${BUILD_DIR:-$WS/build}"
else
    BUILD_DIR="${BUILD_DIR:-$WS/npu-openai-server/build}"
fi

OUTPUT="${OUTPUT:-$BUILD_DIR/npu-openai-server}"
TEMP_OUTPUT="${TEMP_OUTPUT:-$BUILD_DIR/npu-openai-server.tmp}"

if [[ -f "$WS/tests/smoke/test_genie_link.cpp" ]]; then
    SMOKE_SOURCE="${SMOKE_SOURCE:-$WS/tests/smoke/test_genie_link.cpp}"
else
    SMOKE_SOURCE="${SMOKE_SOURCE:-$WS/npu-openai-server/test_genie_link.cpp}"
fi
SMOKE_OUTPUT="${SMOKE_OUTPUT:-$BUILD_DIR/test_genie_link}"

if [[ -f "$WS/configs/genie_config.json" ]]; then
    CONFIG_GENIE="${CONFIG_GENIE:-$WS/configs/genie_config.json}"
else
    CONFIG_GENIE="${CONFIG_GENIE:-$WS/genie_bundle_qwen3/genie_config.json}"
fi

if [[ -f "$WS/configs/htp_backend_ext_config.json" ]]; then
    CONFIG_HTP="${CONFIG_HTP:-$WS/configs/htp_backend_ext_config.json}"
else
    CONFIG_HTP="${CONFIG_HTP:-$WS/genie_bundle_qwen3/htp_backend_ext_config.json}"
fi

if [[ -d "$WS/scripts/device" ]]; then
    DEVICE_SCRIPTS_DIR="${DEVICE_SCRIPTS_DIR:-$WS/scripts/device}"
else
    DEVICE_SCRIPTS_DIR="${DEVICE_SCRIPTS_DIR:-$WS/npu-openai-server/scripts}"
fi

BUNDLE_DIR="${BUNDLE_DIR:-$WS/genie_bundle_qwen3}"

# ----------------------------------------------------------
# COLORI & LOGGING
# ----------------------------------------------------------
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

ERRORS=0
WARNINGS=0

info()    { echo -e "${BLUE}[INFO]${NC} $1"; }
ok()      { echo -e "${GREEN}[OK]${NC} $1"; }
warn()    { echo -e "${YELLOW}[WARN]${NC} $1"; WARNINGS=$((WARNINGS + 1)); }
fail()    { echo -e "${RED}[ERRORE]${NC} $1" >&2; ERRORS=$((ERRORS + 1)); }
section() { echo; echo -e "${BLUE}========== $1 ==========${NC}"; }
abort()   { fail "$1"; exit 1; }

# ----------------------------------------------------------
# HELPER DI RICERCA TOOLCHAIN & ADB
# ----------------------------------------------------------
find_adb() {
    local candidates=()
    [[ -n "${ANDROID_SDK_ROOT:-}" ]] && candidates+=("$ANDROID_SDK_ROOT/platform-tools/adb")
    [[ -n "${ANDROID_HOME:-}" ]] && candidates+=("$ANDROID_HOME/platform-tools/adb")
    candidates+=(
        "$HOME/Android/Sdk/platform-tools/adb"
        "$HOME/Android/sdk/platform-tools/adb"
        "$HOME/android-sdk/platform-tools/adb"
        "$HOME/AndroidStudio/android-sdk/platform-tools/adb"
    )
    if command -v adb >/dev/null 2>&1; then
        candidates+=("$(command -v adb)")
    fi

    ADB=""
    for c in "${candidates[@]}"; do
        if [[ -f "$c" && -x "$c" ]]; then
            ADB="$c"
            break
        fi
    done

    ADB_AVAILABLE=0
    if [[ -n "$ADB" ]]; then
        local pt_dir
        pt_dir="$(dirname "$ADB")"
        export PATH="$pt_dir:$PATH"
        export ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-$(dirname "$pt_dir")}"
        export ANDROID_HOME="${ANDROID_HOME:-$ANDROID_SDK_ROOT}"
        ADB_AVAILABLE=1
    fi
}

find_ndk_clang() {
    NDK_CLANG=""
    if [[ -d "$NDK_DIR" ]]; then
        NDK_CLANG=$(find "$NDK_DIR" -type f -name "aarch64-linux-android28-clang++" -print -quit 2>/dev/null || true)
    fi
}

find_genie() {
    GENIE_HEADER=""
    GENIE_INC=""
    GENIE_LIBRARY=""
    GENIE_LIB=""
    if [[ -d "$QAIRT_SDK" ]]; then
        GENIE_HEADER=$(find "$QAIRT_SDK" -type f -name "GenieDialog.h" -print -quit 2>/dev/null || true)
        [[ -n "$GENIE_HEADER" ]] && GENIE_INC="$(dirname "$GENIE_HEADER")"
    fi
    if [[ -d "$QAIRT_SDK/lib" ]]; then
        GENIE_LIBRARY=$(find "$QAIRT_SDK/lib" -type f -path "*aarch64-android*" -name "libGenie.so" -print -quit 2>/dev/null || true)
        [[ -n "$GENIE_LIBRARY" ]] && GENIE_LIB="$(dirname "$GENIE_LIBRARY")"
    fi
}

check_adb_device() {
    local start_srv="${1:-0}"
    DEVICE_READY=0
    DEVICE_SERIAL="${ANDROID_SERIAL:-}"
    DEVICE_ABI=""
    DEVICE_COUNT=0

    [[ "${ADB_AVAILABLE:-0}" -eq 1 ]] || return 0

    if [[ "$start_srv" -eq 1 ]]; then
        "$ADB" start-server >/dev/null 2>&1 || return 0
    fi

    ADB_OUTPUT=$("$ADB" devices 2>&1 || true)
    DEVICE_COUNT=$(printf '%s\n' "$ADB_OUTPUT" | awk 'NR>1 && $2=="device" {c++} END {print c+0}')

    if [[ -n "$DEVICE_SERIAL" ]]; then
        if printf '%s\n' "$ADB_OUTPUT" | awk -v s="$DEVICE_SERIAL" 'NR>1 && $1==s && $2=="device" {found=1} END{exit !found}'; then
            DEVICE_READY=1
        fi
    elif [[ "$DEVICE_COUNT" -eq 1 ]]; then
        DEVICE_SERIAL=$(printf '%s\n' "$ADB_OUTPUT" | awk 'NR>1 && $2=="device" {print $1; exit}')
        DEVICE_READY=1
    fi

    if [[ "$DEVICE_READY" -eq 1 ]]; then
        DEVICE_ABI=$("$ADB" -s "$DEVICE_SERIAL" shell getprop ro.product.cpu.abi 2>/dev/null | tr -d '\r' || true)
    fi
}
