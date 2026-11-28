
#!/usr/bin/env bash

# ==========================================================
# QNN / QAIRT - BUILD & OPTIONAL DEPLOY
#
# - Controllo ambiente
# - Ricerca automatica NDK e QAIRT
# - Ricerca automatica ADB
# - Compilazione C++
# - Verifica binario
# - Scelta utente per deploy Android
#
# ==========================================================

set -Eeuo pipefail

# ----------------------------------------------------------
# CONFIGURAZIONE
# ----------------------------------------------------------

WS="$HOME/Scaricati/qnn_workspace"

QAIRT_VERSION="2.50.0.260828"

QAIRT_SDK="$WS/qairt/$QAIRT_VERSION"

SERVER_DIR="$WS/npu-openai-server"

SOURCE="$SERVER_DIR/npu-openai-server.cpp"

OUTPUT="$SERVER_DIR/npu-openai-server"

TEMP_OUTPUT="$SERVER_DIR/npu-openai-server.tmp"

CONFIG="$WS/genie_bundle_qwen3/genie_config.json"

DEVICE_DIR="/data/local/tmp/npu_llm"

# ----------------------------------------------------------
# COLORI
# ----------------------------------------------------------

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

ERRORS=0
WARNINGS=0

# ----------------------------------------------------------
# FUNZIONI
# ----------------------------------------------------------

info() {
    echo -e "${BLUE}[INFO]${NC} $1"
}

ok() {
    echo -e "${GREEN}[OK]${NC} $1"
}

warn() {
    echo -e "${YELLOW}[WARN]${NC} $1"
    ((WARNINGS+=1))
}

fail() {
    echo -e "${RED}[ERRORE]${NC} $1" >&2
    ((ERRORS+=1))
}

section() {
    echo
    echo -e "${BLUE}========== $1 ==========${NC}"
}

abort() {
    fail "$1"
    exit 1
}

# ----------------------------------------------------------
# GESTIONE ERRORI
# ----------------------------------------------------------

CURRENT_STEP="inizializzazione"

trap '
    RC=$?
    fail "Operazione fallita durante: $CURRENT_STEP (codice: $RC)"
    exit "$RC"
' ERR

trap '
    warn "Operazione interrotta dall utente."
    exit 130
' INT

# ----------------------------------------------------------
# INTESTAZIONE
# ----------------------------------------------------------

clear

echo "=================================================="
echo "           QNN / QAIRT - BUILD & DEPLOY"
echo "=================================================="
echo
echo "Workspace : $WS"
echo "SDK       : $QAIRT_SDK"
echo "Destinazione Android: $DEVICE_DIR"
echo

# ----------------------------------------------------------
# CONTROLLO STRUMENTI
# ----------------------------------------------------------

CURRENT_STEP="controllo strumenti di sistema"

section "1. STRUMENTI DI SISTEMA"

for CMD in find dirname head awk grep; do
    command -v "$CMD" >/dev/null 2>&1 \
        || abort "Comando '$CMD' non disponibile."
    ok "$CMD disponibile."
done

# ----------------------------------------------------------
# INIZIALIZZAZIONE ANDROID SDK / ADB
# ----------------------------------------------------------

CURRENT_STEP="individuazione Android SDK e ADB"

section "2. INIZIALIZZAZIONE ANDROID SDK"

ADB_CANDIDATES=()

if [[ -n "${ANDROID_SDK_ROOT:-}" ]]; then
    ADB_CANDIDATES+=("$ANDROID_SDK_ROOT/platform-tools/adb")
fi

if [[ -n "${ANDROID_HOME:-}" ]]; then
    ADB_CANDIDATES+=("$ANDROID_HOME/platform-tools/adb")
fi

ADB_CANDIDATES+=(
    "$HOME/Android/Sdk/platform-tools/adb"
    "$HOME/Android/sdk/platform-tools/adb"
    "$HOME/android-sdk/platform-tools/adb"
    "$HOME/AndroidStudio/android-sdk/platform-tools/adb"
)

if command -v adb >/dev/null 2>&1; then
    ADB_CANDIDATES+=("$(command -v adb)")
fi

ADB=""

for CANDIDATE in "${ADB_CANDIDATES[@]}"; do
    if [[ -f "$CANDIDATE" && -x "$CANDIDATE" ]]; then
        ADB="$CANDIDATE"
        break
    fi
done

ADB_AVAILABLE=0
DEVICE_READY=0
DEVICE_SERIAL=""

if [[ -n "$ADB" ]]; then

    PLATFORM_TOOLS_DIR=$(dirname "$ADB")

    export PATH="$PLATFORM_TOOLS_DIR:$PATH"

    export ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-$(dirname "$PLATFORM_TOOLS_DIR")}"
    export ANDROID_HOME="${ANDROID_HOME:-$ANDROID_SDK_ROOT}"

    ADB_AVAILABLE=1

    ok "ADB individuato: $ADB"

    ADB_VERSION=$("$ADB" version 2>&1 | head -n 1 || true)
    info "$ADB_VERSION"

else

    warn "ADB non trovato. Sarà possibile compilare senza deploy."

fi

# ----------------------------------------------------------
# CONTROLLO WORKSPACE
# ----------------------------------------------------------

CURRENT_STEP="controllo workspace"

section "3. WORKSPACE E SDK QAIRT"

[[ -d "$WS" ]] || abort "Workspace non trovato: $WS"
[[ -d "$QAIRT_SDK" ]] || abort "SDK QAIRT non trovato: $QAIRT_SDK"
[[ -d "$WS/ndk" ]] || abort "Cartella NDK mancante."
[[ -d "$SERVER_DIR" ]] || abort "Cartella server mancante."

ok "Workspace e SDK individuati."

# ----------------------------------------------------------
# CONTROLLO SORGENTI
# ----------------------------------------------------------

CURRENT_STEP="controllo file sorgente"

section "4. FILE SORGENTE"

[[ -f "$SOURCE" ]] || abort "Sorgente C++ mancante: $SOURCE"
[[ -d "$SERVER_DIR/third_party" ]] || abort "Directory third_party mancante."
[[ -f "$CONFIG" ]] || abort "genie_config.json mancante: $CONFIG"

ok "File sorgente presenti."

# ----------------------------------------------------------
# COMPILATORE NDK
# ----------------------------------------------------------

CURRENT_STEP="ricerca compilatore NDK"

section "5. COMPILATORE ANDROID NDK"

NDK_CLANG=$(find "$WS/ndk" \
    -type f \
    -name "aarch64-linux-android28-clang++" \
    -print -quit)

[[ -n "$NDK_CLANG" ]] || abort "Compilatore NDK non trovato."
[[ -x "$NDK_CLANG" ]] || abort "Compilatore non eseguibile."

ok "Compilatore: $NDK_CLANG"

# ----------------------------------------------------------
# GENIE HEADER
# ----------------------------------------------------------

CURRENT_STEP="ricerca GenieDialog.h"

section "6. GENIE HEADER"

GENIE_HEADER=$(find "$QAIRT_SDK" \
    -type f \
    -name "GenieDialog.h" \
    -print -quit)

[[ -n "$GENIE_HEADER" ]] || abort "GenieDialog.h non trovato."

GENIE_INC=$(dirname "$GENIE_HEADER")

ok "Header trovato: $GENIE_INC"

# ----------------------------------------------------------
# GENIE LIBRARY
# ----------------------------------------------------------

CURRENT_STEP="ricerca libGenie.so"

section "7. GENIE LIBRARY"

GENIE_LIBRARY=$(find "$QAIRT_SDK/lib" \
    -type f \
    -path "*aarch64-android*" \
    -name "libGenie.so" \
    -print -quit)

[[ -n "$GENIE_LIBRARY" ]] || abort "libGenie.so non trovata."

GENIE_LIB=$(dirname "$GENIE_LIBRARY")

ok "Libreria trovata: $GENIE_LIB"

# ----------------------------------------------------------
# CONTROLLO DISPOSITIVO ANDROID
# ----------------------------------------------------------

section "8. DISPONIBILITÀ ANDROID"

if [[ "$ADB_AVAILABLE" -eq 1 ]]; then

    info "Controllo dispositivo Android..."

    # Il server ADB viene avviato solo se necessario.
    if "$ADB" start-server >/dev/null 2>&1; then

        ADB_OUTPUT=$("$ADB" devices)

        DEVICE_COUNT=$(printf '%s\n' "$ADB_OUTPUT" |
            awk 'NR>1 && $2=="device" {count++} END {print count+0}')

        if [[ "$DEVICE_COUNT" -eq 1 ]]; then

            DEVICE_SERIAL=$(printf '%s\n' "$ADB_OUTPUT" |
                awk 'NR>1 && $2=="device" {print $1; exit}')

            DEVICE_READY=1

            ok "Dispositivo collegato: $DEVICE_SERIAL"

        elif [[ "$DEVICE_COUNT" -gt 1 ]]; then

            warn "Rilevati più dispositivi Android."
            echo "$ADB_OUTPUT"
            warn "Il deploy sarà disabilitato per evitare selezioni errate."

        else

            warn "Nessun dispositivo autorizzato collegato."
            echo "$ADB_OUTPUT"
            warn "Sarà possibile compilare senza deploy."

        fi

    else

        warn "Impossibile inizializzare ADB. Deploy non disponibile."

    fi

else

    warn "ADB non disponibile. Deploy non disponibile."

fi

# ----------------------------------------------------------
# ARCHITETTURA DISPOSITIVO
# ----------------------------------------------------------

if [[ "$DEVICE_READY" -eq 1 ]]; then

    CURRENT_STEP="verifica architettura Android"

    section "9. ARCHITETTURA ANDROID"

    DEVICE_ABI=$("$ADB" -s "$DEVICE_SERIAL" shell \
        getprop ro.product.cpu.abi | tr -d '\r')

    info "Architettura: $DEVICE_ABI"

    if [[ "$DEVICE_ABI" == "arm64-v8a" ]]; then
        ok "Architettura ARM64 compatibile."
    else
        warn "Architettura non compatibile con il compilatore selezionato."
        DEVICE_READY=0
    fi

fi

# ----------------------------------------------------------
# COMPILAZIONE
# ----------------------------------------------------------

CURRENT_STEP="compilazione C++"

section "10. COMPILAZIONE C++"

info "Avvio compilazione..."
echo

rm -f "$TEMP_OUTPUT"

"$NDK_CLANG" \
    -std=c++17 \
    -O2 \
    -Wall \
    -Wextra \
    -static-libstdc++ \
    -I"$SERVER_DIR/third_party" \
    -I"$GENIE_INC" \
    "$SOURCE" \
    -L"$GENIE_LIB" \
    -lGenie \
    -llog \
    -pthread \
    -Wl,-rpath,"$DEVICE_DIR" \
    -o "$TEMP_OUTPUT"

[[ -s "$TEMP_OUTPUT" ]] \
    || abort "Compilazione terminata ma binario assente o vuoto."

# ----------------------------------------------------------
# VERIFICA BINARIO
# ----------------------------------------------------------

CURRENT_STEP="verifica binario compilato"

section "11. VERIFICA BINARIO"

if command -v file >/dev/null 2>&1; then
    file "$TEMP_OUTPUT"
fi

if command -v readelf >/dev/null 2>&1; then

    ELF_HEADER=$(readelf -h "$TEMP_OUTPUT") \
        || abort "Binario ELF non valido."

    grep -q "AArch64" <<< "$ELF_HEADER" \
        || abort "Binario non compilato per AArch64."

    ok "Formato ELF AArch64 verificato."

fi

mv -f "$TEMP_OUTPUT" "$OUTPUT"

ok "Binario generato correttamente."
info "Percorso: $OUTPUT"

# ----------------------------------------------------------
# SCELTA UTENTE: DEPLOY
# ----------------------------------------------------------

section "12. DEPLOY ANDROID"

echo
echo "Compilazione completata."
echo
echo "Binario disponibile:"
echo "$OUTPUT"
echo

if [[ "$DEVICE_READY" -eq 1 ]]; then

    echo "Dispositivo rilevato: $DEVICE_SERIAL"
    echo "Destinazione Android: $DEVICE_DIR"
    echo
    read -r -p "Vuoi procedere con il deploy su Android? [s/N]: " DEPLOY_CHOICE

    case "${DEPLOY_CHOICE,,}" in

        s|si|sì|y|yes)

            info "Deploy selezionato."
            DEPLOY_ENABLED=1

            ;;

        *)

            info "Deploy annullato dall'utente."
            DEPLOY_ENABLED=0

            ;;

    esac

else

    warn "Dispositivo Android non disponibile."
    info "Deploy non eseguibile."
    DEPLOY_ENABLED=0

fi

# ----------------------------------------------------------
# DEPLOY ANDROID
# ----------------------------------------------------------

if [[ "$DEPLOY_ENABLED" -eq 1 ]]; then

    # Creazione directory
    CURRENT_STEP="creazione directory Android"

    section "13. CREAZIONE DIRECTORY"

    "$ADB" -s "$DEVICE_SERIAL" shell \
        mkdir -p "$DEVICE_DIR" \
        || abort "Impossibile creare la directory Android."

    ok "Directory pronta."

    # Trasferimento binario
    CURRENT_STEP="trasferimento binario"

    section "14. TRASFERIMENTO BINARIO"

    "$ADB" -s "$DEVICE_SERIAL" push \
        "$OUTPUT" "$DEVICE_DIR/" \
        || abort "Trasferimento binario fallito."

    ok "Binario trasferito."

    # Trasferimento configurazione
    CURRENT_STEP="trasferimento configurazione"

    section "15. TRASFERIMENTO CONFIGURAZIONE"

    "$ADB" -s "$DEVICE_SERIAL" push \
        "$CONFIG" "$DEVICE_DIR/" \
        || abort "Trasferimento configurazione fallito."

    ok "Configurazione trasferita."

    # Permessi
    CURRENT_STEP="assegnazione permessi"

    section "16. PERMESSI ESECUTIVI"

    "$ADB" -s "$DEVICE_SERIAL" shell \
        chmod +x "$DEVICE_DIR/npu-openai-server" \
        || abort "Impossibile assegnare i permessi."

    ok "Permessi assegnati."

    # Verifica finale
    CURRENT_STEP="verifica finale Android"

    section "17. VERIFICA FINALE"

    "$ADB" -s "$DEVICE_SERIAL" shell \
        ls -lh \
        "$DEVICE_DIR/npu-openai-server" \
        "$DEVICE_DIR/genie_config.json" \
        || abort "Verifica finale fallita."

    DEVICE_PERMISSIONS=$("$ADB" -s "$DEVICE_SERIAL" shell \
        "test -x '$DEVICE_DIR/npu-openai-server' && echo OK" |
        tr -d '\r')

    [[ "$DEVICE_PERMISSIONS" == "OK" ]] \
        || abort "Binario non eseguibile sul dispositivo."

    ok "Deploy completato correttamente."

fi

# ----------------------------------------------------------
# RIEPILOGO
# ----------------------------------------------------------

CURRENT_STEP="riepilogo finale"

section "RIEPILOGO FINALE"

echo
echo "Workspace    : $WS"
echo "SDK QAIRT    : $QAIRT_SDK"
echo "Compilatore  : $NDK_CLANG"
echo "Genie Lib    : $GENIE_LIB"
echo "Binario      : $OUTPUT"

if [[ "$DEPLOY_ENABLED" -eq 1 ]]; then

    echo "Dispositivo  : $DEVICE_SERIAL"
    echo "Destinazione : $DEVICE_DIR"
    echo
    echo -e "${GREEN}BUILD E DEPLOY COMPLETATI${NC}"

else

    echo
    echo -e "${GREEN}BUILD COMPLETATA${NC}"
    echo -e "${YELLOW}DEPLOY NON ESEGUITO${NC}"

fi

echo
echo "Errori   : $ERRORS"
echo "Avvisi   : $WARNINGS"
echo

ok "Procedura terminata."
