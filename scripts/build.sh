#!/usr/bin/env bash
# ==========================================================
# QNN / QAIRT - CROSS-COMPILAZIONE ANDROID ARM64 (NDK r30)
# Uso: ./scripts/build.sh [--smoke] [--clean]
# ==========================================================

set -Eeuo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

BUILD_SMOKE=0
DO_CLEAN=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --smoke) BUILD_SMOKE=1 ;;
        --clean) DO_CLEAN=1 ;;
        -h|--help)
            echo "Uso: $0 [--smoke] [--clean]"
            exit 0
            ;;
        *) abort "Opzione non riconosciuta: $1" ;;
    esac
    shift
done

CURRENT_STEP="inizializzazione"
trap 'RC=$?; fail "Build fallita durante: $CURRENT_STEP (codice: $RC)"; exit "$RC"' ERR
trap 'warn "Build interrotta dall utente."; exit 130' INT

echo "=================================================="
echo "         QNN / QAIRT - BUILD ANDROID ARM64"
echo "=================================================="
echo "Workspace : $WS"
echo "SDK QAIRT : $QAIRT_SDK"
echo "Sorgente  : $SOURCE"
echo "Output    : $OUTPUT"

CURRENT_STEP="controllo prerequisiti"
section "1. CONTROLLO PREREQUISITI"

for CMD in find dirname head readelf file; do
    command -v "$CMD" >/dev/null 2>&1 || abort "Comando '$CMD' non disponibile."
done

[[ -d "$QAIRT_SDK" ]]       || abort "SDK QAIRT non trovato: $QAIRT_SDK"
[[ -d "$NDK_DIR" ]]         || abort "Cartella NDK mancante: $NDK_DIR"
[[ -f "$SOURCE" ]]          || abort "Sorgente C++ mancante: $SOURCE"
[[ -d "$THIRD_PARTY_DIR" ]] || abort "Directory third_party mancante: $THIRD_PARTY_DIR"

find_ndk_clang
[[ -n "$NDK_CLANG" && -x "$NDK_CLANG" ]] || abort "aarch64-linux-android28-clang++ non trovato in $NDK_DIR"
ok "Compilatore: $NDK_CLANG"

find_genie
[[ -n "$GENIE_INC" ]] || abort "GenieDialog.h non trovato in $QAIRT_SDK"
[[ -n "$GENIE_LIB" ]] || abort "libGenie.so non trovata in $QAIRT_SDK/lib"
ok "Genie Include: $GENIE_INC"
ok "Genie Lib    : $GENIE_LIB"

mkdir -p "$BUILD_DIR"
if [[ "$DO_CLEAN" -eq 1 ]]; then
    rm -f "$OUTPUT" "$TEMP_OUTPUT" "$SMOKE_OUTPUT"
    info "Cartella build pulita."
fi

CURRENT_STEP="compilazione npu-openai-server"
section "2. COMPILAZIONE npu-openai-server"

rm -f "$TEMP_OUTPUT"
"$NDK_CLANG" \
    -std=c++17 \
    -O2 \
    -Wall \
    -Wextra \
    -static-libstdc++ \
    -I"$THIRD_PARTY_DIR" \
    -I"$GENIE_INC" \
    "$SOURCE" \
    -L"$GENIE_LIB" \
    -lGenie \
    -llog \
    -pthread \
    -Wl,-rpath,"$DEVICE_DIR" \
    -o "$TEMP_OUTPUT"

[[ -s "$TEMP_OUTPUT" ]] || abort "Compilazione terminata ma binario vuoto."

CURRENT_STEP="verifica ELF AArch64"
section "3. VERIFICA BINARIO"

file "$TEMP_OUTPUT"
ELF_HEADER=$(readelf -h "$TEMP_OUTPUT") || abort "Binario ELF non valido."
grep -q "AArch64" <<< "$ELF_HEADER" || abort "Binario non AArch64."

mv -f "$TEMP_OUTPUT" "$OUTPUT"
ok "Binario pronto: $OUTPUT ($(du -h "$OUTPUT" | awk '{print $1}'))"

if [[ "$BUILD_SMOKE" -eq 1 ]]; then
    CURRENT_STEP="compilazione test_genie_link"
    section "4. COMPILAZIONE SMOKE TEST"
    [[ -f "$SMOKE_SOURCE" ]] || abort "Smoke source mancante: $SMOKE_SOURCE"
    "$NDK_CLANG" \
        -std=c++17 \
        -O2 \
        -static-libstdc++ \
        -I"$GENIE_INC" \
        "$SMOKE_SOURCE" \
        -L"$GENIE_LIB" \
        -lGenie \
        -llog \
        -Wl,-rpath,"$DEVICE_DIR" \
        -o "$SMOKE_OUTPUT"
    ok "Smoke test pronto: $SMOKE_OUTPUT"
fi

echo
ok "Build completata con successo."
