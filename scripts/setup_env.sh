#!/usr/bin/env bash
# ==========================================================
# QNN / QAIRT - BOOTSTRAP AMBIENTE DI SVILUPPO & ARTEFATTI
#
# Scarica / verifica / estrae i componenti esclusi da Git:
#   1. Android NDK r30 LTS (ufficiale Google + verifica SHA1)
#   2. Qualcomm QAIRT SDK 2.50.0.260828 (da zip locale o download)
#   3. 4 Context Binaries (.bin) del modello (da Release / URL)
#   4. Dipendenze header-only third_party & check ADB
#
# Uso:
#   ./scripts/setup_env.sh [opzioni]
# ==========================================================

set -Eeuo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

# ----------------------------------------------------------
# COSTANTI UFFICIALI
# ----------------------------------------------------------
NDK_VERSION="r30"
NDK_ZIP_NAME="android-ndk-r30-linux.zip"
NDK_URL="https://dl.google.com/android/repository/${NDK_ZIP_NAME}"
NDK_SHA1="5107f898313790e449e87eee2183d9a20602dee9"

QAIRT_ZIP_NAME="v${QAIRT_VERSION}.zip"
QAIRT_COMMUNITY_URL="https://softwarecenter.qualcomm.com/api/download/software/sdks/Qualcomm_AI_Runtime_Community/All/${QAIRT_VERSION}/${QAIRT_ZIP_NAME}"

GITHUB_REPO="tonyno92/oneplus-pad2-npu-server"

# ----------------------------------------------------------
# OPZIONI CLI
# ----------------------------------------------------------
FORCE=0
KEEP_ZIPS=0
NON_INTERACTIVE=0
DOWNLOAD_NDK=1
DOWNLOAD_QAIRT=0
NDK_ZIP_PATH=""
QAIRT_ZIP_PATH=""
MODEL_BASE_URL=""
RELEASE_TAG=""
PUSH_RUNTIME=0
RUN_CHECK=1

usage() {
    cat <<EOF
Uso: $0 [opzioni]

Opzioni:
  --ndk-zip <file>         Usa uno zip locale di android-ndk-r30-linux.zip invece di scaricarlo
  --skip-ndk               Salta controllo/download Android NDK
  --qairt-zip <file>       Estrae QAIRT da uno zip locale (v${QAIRT_VERSION}.zip)
  --download-qairt         Tenta il download diretto di QAIRT Community ${QAIRT_VERSION}
  --release-tag <tag>      Scarica i 4 .bin dalle GitHub Releases di $GITHUB_REPO (es. v1.0.0)
  --model-url <base_url>   Scarica i 4 .bin da un URL base custom (es. https://.../download)
  --push-runtime           Copia su tablet (via ADB) le librerie QNN/Genie .so da QAIRT
  --force                  Reinstalla/sovrascrive anche se già presente
  --keep-zips              Non elimina gli archivi scaricati in .setup_tmp/
  --no-check               Non esegue ./scripts/check_deploy.sh al termine
  -y, --yes                Modalità non interattiva
  -h, --help               Mostra questo aiuto
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --ndk-zip)        NDK_ZIP_PATH="${2:-}"; shift ;;
        --skip-ndk)       DOWNLOAD_NDK=0 ;;
        --qairt-zip)      QAIRT_ZIP_PATH="${2:-}"; shift ;;
        --download-qairt) DOWNLOAD_QAIRT=1 ;;
        --release-tag)    RELEASE_TAG="${2:-}"; shift ;;
        --model-url)      MODEL_BASE_URL="${2:-}"; shift ;;
        --push-runtime)   PUSH_RUNTIME=1 ;;
        --force)          FORCE=1 ;;
        --keep-zips)      KEEP_ZIPS=1 ;;
        --no-check)       RUN_CHECK=0 ;;
        -y|--yes)         NON_INTERACTIVE=1 ;;
        -h|--help)        usage; exit 0 ;;
        *) abort "Opzione non riconosciuta: $1 (usa --help)" ;;
    esac
    shift
done

if [[ -n "$RELEASE_TAG" && -z "$MODEL_BASE_URL" ]]; then
    MODEL_BASE_URL="https://github.com/${GITHUB_REPO}/releases/download/${RELEASE_TAG}"
fi

# ----------------------------------------------------------
# GESTIONE TEMP SU DISCO REALE (EVITA /tmp tmpfs)
# ----------------------------------------------------------
SETUP_TMP="$WS/.setup_tmp"
mkdir -p "$SETUP_TMP"
export TMPDIR="$SETUP_TMP"
export TEMP="$SETUP_TMP"
export TMP="$SETUP_TMP"

CURRENT_STEP="inizializzazione"

cleanup() {
    if [[ "$KEEP_ZIPS" -eq 0 && -d "$SETUP_TMP" ]]; then
        rm -rf "$SETUP_TMP"
    fi
}

trap cleanup EXIT
trap 'RC=$?; fail "Setup fallito durante: $CURRENT_STEP (codice: $RC)"; exit "$RC"' ERR
trap 'warn "Setup interrotto dall utente."; exit 130' INT

# ----------------------------------------------------------
# HELPER DOWNLOAD & ESTRAZIONE
# ----------------------------------------------------------
download_file() {
    local url="$1"
    local dest="$2"
    if command -v curl >/dev/null 2>&1; then
        curl -fL --retry 3 --retry-delay 2 --progress-bar -o "$dest" "$url"
    elif command -v wget >/dev/null 2>&1; then
        wget --tries=3 -O "$dest" "$url"
    else
        abort "Né 'curl' né 'wget' trovati nel sistema."
    fi
}

extract_qairt_zip() {
    local zip_file="$1"
    [[ -f "$zip_file" ]] || abort "File zip QAIRT non trovato: $zip_file"
    info "Analisi struttura archivio QAIRT: $zip_file"

    local first_entry
    first_entry=$(unzip -Z1 "$zip_file" 2>/dev/null | head -n 1 || unzip -qql "$zip_file" | awk 'NR==1{print $NF}')

    mkdir -p "$WS/qairt"
    if [[ "$first_entry" == qairt/${QAIRT_VERSION}/* || "$first_entry" == qairt/${QAIRT_VERSION} ]]; then
        unzip -q -o "$zip_file" -d "$WS"
    elif [[ "$first_entry" == ${QAIRT_VERSION}/* || "$first_entry" == ${QAIRT_VERSION} ]]; then
        unzip -q -o "$zip_file" -d "$WS/qairt"
    else
        mkdir -p "$QAIRT_SDK"
        unzip -q -o "$zip_file" -d "$QAIRT_SDK"
    fi
}

# ----------------------------------------------------------
# INTESTAZIONE
# ----------------------------------------------------------
echo "=================================================="
echo "      QNN / QAIRT - SETUP AMBIENTE WORKSPACE"
echo "=================================================="
echo "Workspace    : $WS"
echo "QAIRT target : $QAIRT_SDK"
echo "NDK target   : $NDK_DIR/android-ndk-$NDK_VERSION"
echo "Bundle dir   : $BUNDLE_DIR"
echo "Temp dir     : $SETUP_TMP (no tmpfs)"

# ----------------------------------------------------------
# 1. STRUMENTI HOST DI BASE
# ----------------------------------------------------------
CURRENT_STEP="controllo prerequisiti host"
section "1. STRUMENTI DI SISTEMA"

for CMD in unzip find awk grep python3 file readelf; do
    if command -v "$CMD" >/dev/null 2>&1; then
        ok "$CMD disponibile."
    else
        warn "$CMD non trovato (consigliato installarlo su Fedora: sudo dnf install $CMD)."
    fi
done

if command -v curl >/dev/null 2>&1 || command -v wget >/dev/null 2>&1; then
    ok "Client HTTP disponibile (curl/wget)."
else
    abort "Installa almeno curl o wget."
fi

find_adb
if [[ "$ADB_AVAILABLE" -eq 1 ]]; then
    ok "ADB disponibile: $ADB"
else
    warn "ADB non trovato. Su Fedora: sudo dnf install android-tools (oppure installa Android SDK Platform-Tools)."
fi

# ----------------------------------------------------------
# 2. THIRD-PARTY HEADER-ONLY (httplib.h / json.hpp)
# ----------------------------------------------------------
CURRENT_STEP="verifica third_party"
section "2. LIBRERIE HEADER-ONLY (third_party)"

mkdir -p "$THIRD_PARTY_DIR"
if [[ ! -s "$THIRD_PARTY_DIR/httplib.h" ]]; then
    info "httplib.h mancante, download da yhirose/cpp-httplib..."
    download_file "https://raw.githubusercontent.com/yhirose/cpp-httplib/master/httplib.h" "$THIRD_PARTY_DIR/httplib.h"
fi
ok "httplib.h presente ($THIRD_PARTY_DIR/httplib.h)"

if [[ ! -s "$THIRD_PARTY_DIR/json.hpp" ]]; then
    info "json.hpp mancante, download da nlohmann/json..."
    download_file "https://github.com/nlohmann/json/releases/latest/download/json.hpp" "$THIRD_PARTY_DIR/json.hpp"
fi
ok "json.hpp presente ($THIRD_PARTY_DIR/json.hpp)"

# ----------------------------------------------------------
# 3. ANDROID NDK r30 LTS
# ----------------------------------------------------------
CURRENT_STEP="setup Android NDK r30"
section "3. ANDROID NDK $NDK_VERSION"

find_ndk_clang
if [[ -n "$NDK_CLANG" && -x "$NDK_CLANG" && "$FORCE" -eq 0 ]]; then
    ok "Android NDK già configurato: $NDK_CLANG"
elif [[ "$DOWNLOAD_NDK" -eq 0 ]]; then
    warn "Setup NDK saltato (--skip-ndk)."
else
    mkdir -p "$NDK_DIR"
    LOCAL_NDK_ZIP=""

    if [[ -n "$NDK_ZIP_PATH" ]]; then
        [[ -f "$NDK_ZIP_PATH" ]] || abort "Zip NDK specificato non trovato: $NDK_ZIP_PATH"
        LOCAL_NDK_ZIP="$NDK_ZIP_PATH"
        info "Uso zip NDK locale: $LOCAL_NDK_ZIP"
    elif [[ -f "$HOME/Scaricati/$NDK_ZIP_NAME" ]]; then
        LOCAL_NDK_ZIP="$HOME/Scaricati/$NDK_ZIP_NAME"
        info "Trovato zip NDK esistente in ~/Scaricati: $LOCAL_NDK_ZIP"
    elif [[ -f "$WS/$NDK_ZIP_NAME" ]]; then
        LOCAL_NDK_ZIP="$WS/$NDK_ZIP_NAME"
        info "Trovato zip NDK nel workspace: $LOCAL_NDK_ZIP"
    else
        LOCAL_NDK_ZIP="$SETUP_TMP/$NDK_ZIP_NAME"
        info "Download Android NDK $NDK_VERSION (~738 MB) da Google..."
        download_file "$NDK_URL" "$LOCAL_NDK_ZIP"
    fi

    if command -v sha1sum >/dev/null 2>&1; then
        info "Verifica checksum SHA1 NDK..."
        ACTUAL_SHA1=$(sha1sum "$LOCAL_NDK_ZIP" | awk '{print $1}')
        if [[ "$ACTUAL_SHA1" == "$NDK_SHA1" ]]; then
            ok "SHA1 NDK verificato: $ACTUAL_SHA1"
        else
            abort "Checksum SHA1 NDK non valido! Atteso=$NDK_SHA1, Trovato=$ACTUAL_SHA1"
        fi
    fi

    if [[ "$FORCE" -eq 1 && -d "$NDK_DIR/android-ndk-$NDK_VERSION" ]]; then
        rm -rf "$NDK_DIR/android-ndk-$NDK_VERSION"
    fi

    info "Estrazione NDK in $NDK_DIR (può richiedere 15-30s)..."
    unzip -q -o "$LOCAL_NDK_ZIP" -d "$NDK_DIR"

    find_ndk_clang
    [[ -n "$NDK_CLANG" && -x "$NDK_CLANG" ]] || abort "Estrazione NDK completata ma clang++ non trovato!"
    ok "Android NDK pronto: $NDK_CLANG"
fi

# ----------------------------------------------------------
# 4. QUALCOMM QAIRT SDK 2.50.0.260828
# ----------------------------------------------------------
CURRENT_STEP="setup QAIRT SDK"
section "4. QUALCOMM QAIRT SDK ($QAIRT_VERSION)"

find_genie
if [[ -n "$GENIE_INC" && -n "$GENIE_LIB" && "$FORCE" -eq 0 ]]; then
    ok "QAIRT SDK già presente e valido ($QAIRT_SDK)"
else
    LOCAL_QAIRT_ZIP=""
    if [[ -n "$QAIRT_ZIP_PATH" ]]; then
        LOCAL_QAIRT_ZIP="$QAIRT_ZIP_PATH"
    elif [[ -f "$WS/$QAIRT_ZIP_NAME" ]]; then
        LOCAL_QAIRT_ZIP="$WS/$QAIRT_ZIP_NAME"
        info "Trovato $QAIRT_ZIP_NAME nel workspace."
    elif [[ -f "$HOME/Scaricati/$QAIRT_ZIP_NAME" ]]; then
        LOCAL_QAIRT_ZIP="$HOME/Scaricati/$QAIRT_ZIP_NAME"
        info "Trovato $QAIRT_ZIP_NAME in ~/Scaricati."
    elif [[ "$DOWNLOAD_QAIRT" -eq 1 ]]; then
        LOCAL_QAIRT_ZIP="$SETUP_TMP/$QAIRT_ZIP_NAME"
        info "Tentativo download QAIRT Community $QAIRT_VERSION..."
        if ! download_file "$QAIRT_COMMUNITY_URL" "$LOCAL_QAIRT_ZIP"; then
            warn "Download diretto QAIRT fallito (potrebbe richiedere login Qualcomm Software Center / QPM3)."
            LOCAL_QAIRT_ZIP=""
        fi
    fi

    if [[ -n "$LOCAL_QAIRT_ZIP" && -f "$LOCAL_QAIRT_ZIP" ]]; then
        extract_qairt_zip "$LOCAL_QAIRT_ZIP"
        find_genie
        if [[ -n "$GENIE_INC" && -n "$GENIE_LIB" ]]; then
            ok "QAIRT SDK estratto correttamente in $QAIRT_SDK"
        else
            abort "QAIRT estratto ma mancano GenieDialog.h o libGenie.so in $QAIRT_SDK"
        fi
    else
        warn "QAIRT SDK $QAIRT_VERSION non trovato in $QAIRT_SDK."
        echo "  Scarica la versione $QAIRT_VERSION da una delle fonti ufficiali Qualcomm:"
        echo "    - https://softwarecenter.qualcomm.com/ (Qualcomm AI Runtime Community)"
        echo "    - https://qpm.qualcomm.com/#/main/tools/details/Qualcomm_AI_Runtime_SDK"
        echo "  Poi esegui: $0 --qairt-zip /percorso/$QAIRT_ZIP_NAME"
    fi
fi

# ----------------------------------------------------------
# 5. BUNDLE MODELLO (4 SHARD .bin + tokenizer.json)
# ----------------------------------------------------------
CURRENT_STEP="verifica bundle modello"
section "5. CONTEXT BINARIES QWEN3-4B (W4A16)"

mkdir -p "$BUNDLE_DIR"
MISSING_BINS=0
for i in 1 2 3 4; do
    BIN_FILE="qwen3_4b_instruct_2507_part${i}_of_4.bin"
    if [[ -s "$BUNDLE_DIR/$BIN_FILE" && "$FORCE" -eq 0 ]]; then
        ok "Shard $i/4 presente ($(du -h "$BUNDLE_DIR/$BIN_FILE" | awk '{print $1}'))"
    else
        MISSING_BINS=1
        if [[ -n "$MODEL_BASE_URL" ]]; then
            info "Download $BIN_FILE da $MODEL_BASE_URL..."
            download_file "${MODEL_BASE_URL%/}/${BIN_FILE}" "$BUNDLE_DIR/$BIN_FILE"
            ok "Scaricato $BIN_FILE ($(du -h "$BUNDLE_DIR/$BIN_FILE" | awk '{print $1}'))"
            MISSING_BINS=0
        else
            warn "Mancante: $BUNDLE_DIR/$BIN_FILE"
        fi
    fi
done

if [[ ! -s "$BUNDLE_DIR/tokenizer.json" ]]; then
    if [[ -n "$MODEL_BASE_URL" ]]; then
        info "Tentativo download tokenizer.json da $MODEL_BASE_URL..."
        download_file "${MODEL_BASE_URL%/}/tokenizer.json" "$BUNDLE_DIR/tokenizer.json" || warn "tokenizer.json non scaricato."
    else
        warn "Mancante: $BUNDLE_DIR/tokenizer.json"
    fi
else
    ok "tokenizer.json presente ($(du -h "$BUNDLE_DIR/tokenizer.json" | awk '{print $1}'))"
fi

if [[ "$MISSING_BINS" -eq 1 && -z "$MODEL_BASE_URL" ]]; then
    echo "  Per scaricare gli shard .bin:"
    echo "    - Da GitHub Release : $0 --release-tag <TAG>"
    echo "    - Da URL custom     : $0 --model-url <BASE_URL>"
    echo "    - Da Qualcomm AI Hub: python3 $WS/scripts/model/link_and_download.py"
fi

# ----------------------------------------------------------
# 6. OPZIONALE: PUSH LIBRERIE RUNTIME QNN/GENIE SU TABLET NUOVO
# ----------------------------------------------------------
if [[ "$PUSH_RUNTIME" -eq 1 ]]; then
    CURRENT_STEP="push librerie runtime QNN/Genie su Android"
    section "6. PUSH RUNTIME QNN/GENIE SU DEVICE"

    [[ -n "$GENIE_LIB" ]] || abort "QAIRT SDK necessario per --push-runtime."
    [[ "$ADB_AVAILABLE" -eq 1 ]] || abort "ADB necessario per --push-runtime."
    check_adb_device 1
    [[ "$DEVICE_READY" -eq 1 ]] || abort "Nessun dispositivo ADB autorizzato collegato."
    [[ "$DEVICE_ABI" == "arm64-v8a" ]] || abort "ABI incompatibile ($DEVICE_ABI)"

    SKEL_DIR="$QAIRT_SDK/lib/hexagon-v75/unsigned"
    BIN_ANDROID_DIR="$QAIRT_SDK/bin/aarch64-android"

    "$ADB" -s "$DEVICE_SERIAL" shell mkdir -p "$DEVICE_DIR"

    for LIB in libGenie.so libQnnHtp.so libQnnSystem.so libQnnHtpNetRunExtensions.so libQnnHtpV75Stub.so libQnnHtpV75CalculatorStub.so; do
        if [[ -f "$GENIE_LIB/$LIB" ]]; then
            "$ADB" -s "$DEVICE_SERIAL" push "$GENIE_LIB/$LIB" "$DEVICE_DIR/"
        else
            warn "Libreria opzionale/attesa non trovata in $GENIE_LIB: $LIB"
        fi
    done

    for SKEL in libQnnHtpV75Skel.so libCalculator_skel.so; do
        if [[ -f "$SKEL_DIR/$SKEL" ]]; then
            "$ADB" -s "$DEVICE_SERIAL" push "$SKEL_DIR/$SKEL" "$DEVICE_DIR/"
        else
            warn "Skeleton non trovato in $SKEL_DIR: $SKEL"
        fi
    done

    for TOOL in genie-t2t-run qnn-platform-validator; do
        if [[ -f "$BIN_ANDROID_DIR/$TOOL" ]]; then
            "$ADB" -s "$DEVICE_SERIAL" push "$BIN_ANDROID_DIR/$TOOL" "$DEVICE_DIR/"
        fi
    done

    "$ADB" -s "$DEVICE_SERIAL" shell "chmod +x '$DEVICE_DIR/'* 2>/dev/null || true"
    ok "Librerie runtime QAIRT V75 trasferite in $DEVICE_DIR."
fi

# ----------------------------------------------------------
# 7. CONTROLLO FINALE AMBIENTE
# ----------------------------------------------------------
echo
if [[ "$RUN_CHECK" -eq 1 && -x "$WS/scripts/check_deploy.sh" ]]; then
    CURRENT_STEP="esecuzione check_deploy.sh"
    section "7. VERIFICA FINALE AMBIENTE"
    "$WS/scripts/check_deploy.sh" || warn "check_deploy.sh ha rilevato errori o avvisi (vedi sopra)."
fi

echo
ok "Setup terminato (errori=$ERRORS, avvisi=$WARNINGS)."