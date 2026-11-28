
#!/usr/bin/env bash

# ==========================================================
# QNN / QAIRT - BUILD & DEPLOY CHECK
#
# Modalità: DRY-RUN / SOLO LETTURA
#
# - Nessuna compilazione
# - Nessun trasferimento ADB
# - Nessuna modifica ai file
# - Nessuna modifica ai permessi
# - Nessuna creazione di directory
# - Nessuna modifica permanente all'ambiente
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
# FUNZIONI MESSAGGI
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
    echo -e "${RED}[ERRORE]${NC} $1"
    ((ERRORS+=1))
}

section() {
    echo
    echo -e "${BLUE}========== $1 ==========${NC}"
}

# ----------------------------------------------------------
# INTESTAZIONE
# ----------------------------------------------------------

clear

echo "=================================================="
echo "       QNN / QAIRT - CONTROLLO AMBIENTE"
echo "=================================================="
echo
echo "Modalità: DRY-RUN / SOLA LETTURA"
echo "Workspace: $WS"
echo

warn "Nessuna operazione di compilazione o deploy verrà eseguita."

# ----------------------------------------------------------
# CONTROLLO COMANDI DI SISTEMA
# ----------------------------------------------------------

section "1. STRUMENTI DI SISTEMA"

for CMD in find dirname head awk grep; do

    if command -v "$CMD" >/dev/null 2>&1; then
        ok "$CMD disponibile: $(command -v "$CMD")"
    else
        fail "$CMD non installato o non presente nel PATH."
    fi

done

# ----------------------------------------------------------
# INIZIALIZZAZIONE ANDROID SDK / ADB
# ----------------------------------------------------------

section "2. INIZIALIZZAZIONE ANDROID SDK"

ADB_CANDIDATES=()

# Percorsi configurati nell'ambiente
if [[ -n "${ANDROID_SDK_ROOT:-}" ]]; then
    ADB_CANDIDATES+=(
        "$ANDROID_SDK_ROOT/platform-tools/adb"
    )
fi

if [[ -n "${ANDROID_HOME:-}" ]]; then
    ADB_CANDIDATES+=(
        "$ANDROID_HOME/platform-tools/adb"
    )
fi

# Percorsi standard Android Studio Linux
ADB_CANDIDATES+=(
    "$HOME/Android/Sdk/platform-tools/adb"
    "$HOME/Android/sdk/platform-tools/adb"
)

# Percorsi alternativi sotto HOME
ADB_CANDIDATES+=(
    "$HOME/android-sdk/platform-tools/adb"
    "$HOME/AndroidStudio/android-sdk/platform-tools/adb"
)

# ADB eventualmente già presente nel PATH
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

if [[ -n "$ADB" ]]; then

    PLATFORM_TOOLS_DIR=$(dirname "$ADB")

    # Modifica temporanea del PATH dello script
    export PATH="$PLATFORM_TOOLS_DIR:$PATH"

    export ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-$(dirname "$PLATFORM_TOOLS_DIR")}"

    export ANDROID_HOME="${ANDROID_HOME:-$ANDROID_SDK_ROOT}"

    ok "ADB individuato: $ADB"
    ok "Platform Tools: $PLATFORM_TOOLS_DIR"

    ADB_VERSION=$("$ADB" version 2>&1 | head -n 1 || true)

    info "Versione ADB: $ADB_VERSION"

    info "ANDROID_SDK_ROOT: $ANDROID_SDK_ROOT"
    info "ANDROID_HOME: $ANDROID_HOME"

else

    fail "ADB non trovato."

    warn "Verificare Android SDK Platform-Tools."
    warn "Percorso standard atteso: $HOME/Android/Sdk/platform-tools/adb"

fi

# ----------------------------------------------------------
# CONTROLLO WORKSPACE
# ----------------------------------------------------------

section "3. WORKSPACE E SDK QAIRT"

if [[ -d "$WS" ]]; then
    ok "Workspace trovato: $WS"
else
    fail "Workspace non trovato: $WS"
fi

if [[ -d "$QAIRT_SDK" ]]; then
    ok "SDK QAIRT trovato: $QAIRT_SDK"
else
    fail "SDK QAIRT non trovato: $QAIRT_SDK"
fi

if [[ -d "$WS/ndk" ]]; then
    ok "Cartella NDK trovata: $WS/ndk"
else
    fail "Cartella NDK mancante."
fi

if [[ -d "$SERVER_DIR" ]]; then
    ok "Cartella server trovata."
else
    fail "Cartella server mancante."
fi

# ----------------------------------------------------------
# CONTROLLO SORGENTI
# ----------------------------------------------------------

section "4. FILE SORGENTE"

if [[ -f "$SOURCE" ]]; then
    ok "Sorgente C++ presente."
    info "$SOURCE"
else
    fail "Sorgente C++ mancante: $SOURCE"
fi

if [[ -d "$SERVER_DIR/third_party" ]]; then
    ok "Directory third_party presente."
else
    fail "Directory third_party mancante."
fi

if [[ -f "$CONFIG" ]]; then
    ok "genie_config.json presente."
    info "$CONFIG"
else
    fail "genie_config.json mancante: $CONFIG"
fi

# ----------------------------------------------------------
# INDIVIDUAZIONE COMPILATORE NDK
# ----------------------------------------------------------

section "5. COMPILATORE ANDROID NDK"

NDK_CLANG=""

if [[ -d "$WS/ndk" ]]; then

    NDK_CLANG=$(find "$WS/ndk" \
        -type f \
        -name "aarch64-linux-android28-clang++" \
        -print -quit 2>/dev/null || true)

fi

if [[ -n "$NDK_CLANG" ]]; then

    ok "Compilatore trovato."
    info "$NDK_CLANG"

    if [[ -x "$NDK_CLANG" ]]; then
        ok "Compilatore eseguibile."
    else
        fail "Compilatore non eseguibile."
    fi

else

    fail "aarch64-linux-android28-clang++ non trovato."

fi

# ----------------------------------------------------------
# INDIVIDUAZIONE GENIE HEADER
# ----------------------------------------------------------

section "6. GENIE HEADER"

GENIE_HEADER=""
GENIE_INC=""

if [[ -d "$QAIRT_SDK" ]]; then

    GENIE_HEADER=$(find "$QAIRT_SDK" \
        -type f \
        -name "GenieDialog.h" \
        -print -quit 2>/dev/null || true)

fi

if [[ -n "$GENIE_HEADER" ]]; then

    GENIE_INC=$(dirname "$GENIE_HEADER")

    ok "GenieDialog.h trovato."
    info "Include directory: $GENIE_INC"

else

    fail "GenieDialog.h non trovato nell'SDK QAIRT."

fi

# ----------------------------------------------------------
# INDIVIDUAZIONE GENIE LIBRARY
# ----------------------------------------------------------

section "7. GENIE LIBRARY"

GENIE_LIBRARY=""
GENIE_LIB=""

if [[ -d "$QAIRT_SDK/lib" ]]; then

    GENIE_LIBRARY=$(find "$QAIRT_SDK/lib" \
        -type f \
        -path "*aarch64-android*" \
        -name "libGenie.so" \
        -print -quit 2>/dev/null || true)

fi

if [[ -n "$GENIE_LIBRARY" ]]; then

    GENIE_LIB=$(dirname "$GENIE_LIBRARY")

    ok "libGenie.so trovata."
    info "Library directory: $GENIE_LIB"

else

    fail "libGenie.so non trovata per Android ARM64."

fi

# ----------------------------------------------------------
# CONTROLLO DISPOSITIVO ANDROID
# ----------------------------------------------------------

section "8. DISPOSITIVO ANDROID"

DEVICE_COUNT=0

if [[ -n "$ADB" ]]; then

    info "Interrogazione dispositivi ADB..."

    # Non avvia il server ADB.
    ADB_OUTPUT=$("$ADB" devices 2>&1 || true)

    if grep -q "List of devices attached" <<< "$ADB_OUTPUT"; then

        DEVICE_COUNT=$(printf '%s\n' "$ADB_OUTPUT" |
            awk 'NR>1 && $2=="device" {count++} END {print count+0}')

        if [[ "$DEVICE_COUNT" -eq 1 ]]; then

            ok "Un dispositivo autorizzato e collegato."

        elif [[ "$DEVICE_COUNT" -gt 1 ]]; then

            warn "Rilevati più dispositivi Android."
            echo "$ADB_OUTPUT"

        else

            fail "Nessun dispositivo Android autorizzato."
            echo "$ADB_OUTPUT"

        fi

        # Segnala dispositivi non autorizzati
        if grep -q "unauthorized" <<< "$ADB_OUTPUT"; then
            warn "Rilevato almeno un dispositivo non autorizzato."
        fi

        if grep -q "offline" <<< "$ADB_OUTPUT"; then
            warn "Rilevato almeno un dispositivo offline."
        fi

    else

        fail "Impossibile ottenere l'elenco dei dispositivi."
        echo "$ADB_OUTPUT"

    fi

else

    fail "Controllo dispositivo impossibile: ADB non disponibile."

fi

# ----------------------------------------------------------
# CONTROLLO BINARIO LOCALE
# ----------------------------------------------------------

section "9. BINARIO LOCALE"

if [[ -f "$OUTPUT" ]]; then

    ok "Binario già presente."
    info "$OUTPUT"

    if [[ -s "$OUTPUT" ]]; then
        ok "Binario non vuoto."
    else
        warn "Binario esistente ma vuoto."
    fi

else

    warn "Binario non ancora compilato."

fi

# ----------------------------------------------------------
# SIMULAZIONE COMPILAZIONE
# ----------------------------------------------------------

section "10. COMANDO DI COMPILAZIONE PREVISTO"

if [[ -n "$NDK_CLANG" && -n "$GENIE_INC" && -n "$GENIE_LIB" ]]; then

    echo
    echo "Il seguente comando verrebbe eseguito:"
    echo

    printf '%q ' "$NDK_CLANG" \
        -std=c++17 \
        -O2 \
        -Wall \
        -Wextra \
        -static-libstdc++ \
        "-I$SERVER_DIR/third_party" \
        "-I$GENIE_INC" \
        "$SOURCE" \
        "-L$GENIE_LIB" \
        -lGenie \
        -llog \
        -pthread \
        "-Wl,-rpath,$DEVICE_DIR" \
        -o "$OUTPUT"

    echo
    ok "Comando di compilazione generato."

else

    warn "Comando di compilazione incompleto: dipendenze mancanti."

fi

# ----------------------------------------------------------
# SIMULAZIONE DEPLOY
# ----------------------------------------------------------

section "11. OPERAZIONI ADB PREVISTE"

if [[ -n "$ADB" ]]; then

    echo
    echo "I seguenti comandi verrebbero eseguiti:"
    echo

    echo "1. Creazione directory:"
    echo "'$ADB' shell mkdir -p '$DEVICE_DIR'"

    echo
    echo "2. Trasferimento binario:"
    echo "'$ADB' push '$OUTPUT' '$DEVICE_DIR/'"

    echo
    echo "3. Trasferimento configurazione:"
    echo "'$ADB' push '$CONFIG' '$DEVICE_DIR/'"

    echo
    echo "4. Assegnazione permessi:"
    echo "'$ADB' shell chmod +x '$DEVICE_DIR/npu-openai-server'"

    echo
    echo "5. Verifica file:"
    echo "'$ADB' shell ls -lh '$DEVICE_DIR/'"

else

    warn "ADB non disponibile: impossibile generare i comandi completi."

fi

# ----------------------------------------------------------
# RIEPILOGO FINALE
# ----------------------------------------------------------

section "12. RIEPILOGO FINALE"

echo
echo "Workspace       : $WS"
echo "SDK QAIRT       : $QAIRT_SDK"
echo "NDK Compiler    : ${NDK_CLANG:-NON TROVATO}"
echo "Genie Include   : ${GENIE_INC:-NON TROVATO}"
echo "Genie Library   : ${GENIE_LIB:-NON TROVATA}"
echo "ADB             : ${ADB:-NON TROVATO}"
echo "Dispositivi     : $DEVICE_COUNT"
echo "Errori          : $ERRORS"
echo "Avvisi          : $WARNINGS"

echo

if [[ "$ERRORS" -eq 0 && "$WARNINGS" -eq 0 ]]; then

    echo -e "${GREEN}=========================================="
    echo " AMBIENTE COMPLETAMENTE VERIFICATO"
    echo -e "==========================================${NC}"

elif [[ "$ERRORS" -eq 0 ]]; then

    echo -e "${YELLOW}=========================================="
    echo " VERIFICA COMPLETATA CON AVVISI"
    echo -e "==========================================${NC}"

else

    echo -e "${RED}=========================================="
    echo " VERIFICA FALLITA"
    echo -e "==========================================${NC}"

fi

echo
echo "Modalità DRY-RUN terminata."
echo "Nessuna compilazione o operazione di deploy eseguita."
echo

# ----------------------------------------------------------
# CODICE DI USCITA
# ----------------------------------------------------------

if [[ "$ERRORS" -gt 0 ]]; then
    exit 1
fi

exit 0
