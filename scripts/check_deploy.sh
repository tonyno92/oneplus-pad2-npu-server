#!/usr/bin/env bash
# ==========================================================
# QNN / QAIRT - CONTROLLO AMBIENTE (DRY-RUN / SOLA LETTURA)
# ==========================================================

set -Eeuo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

echo "=================================================="
echo "       QNN / QAIRT - CONTROLLO AMBIENTE"
echo "=================================================="
echo "Modalità  : DRY-RUN / SOLA LETTURA"
echo "Workspace : $WS"
echo "Target LAN: http://$PAD_IP:$PAD_PORT"
echo
warn "Nessuna operazione di compilazione o deploy verrà eseguita."

section "1. STRUMENTI DI SISTEMA"
for CMD in find dirname head awk grep file readelf curl python3; do
    if command -v "$CMD" >/dev/null 2>&1; then
        ok "$CMD disponibile: $(command -v "$CMD")"
    else
        if [[ "$CMD" == "curl" || "$CMD" == "python3" ]]; then
            warn "$CMD non trovato (richiesto solo da test_api.sh)."
        else
            fail "$CMD non installato o non presente nel PATH."
        fi
    fi
done

section "2. INIZIALIZZAZIONE ANDROID SDK"
find_adb
if [[ "$ADB_AVAILABLE" -eq 1 ]]; then
    ok "ADB individuato: $ADB"
    info "$("$ADB" version 2>&1 | head -n 1 || true)"
    info "ANDROID_SDK_ROOT: $ANDROID_SDK_ROOT"
else
    fail "ADB non trovato."
fi

section "3. WORKSPACE, SDK E CONFIG"
[[ -d "$WS" ]]               && ok "Workspace: $WS" || fail "Workspace mancante: $WS"
[[ -d "$QAIRT_SDK" ]]        && ok "SDK QAIRT: $QAIRT_SDK" || fail "SDK QAIRT mancante: $QAIRT_SDK"
[[ -d "$NDK_DIR" ]]          && ok "NDK dir  : $NDK_DIR" || fail "NDK mancante: $NDK_DIR"
[[ -f "$SOURCE" ]]           && ok "Sorgente : $SOURCE" || fail "Sorgente mancante: $SOURCE"
[[ -d "$THIRD_PARTY_DIR" ]]  && ok "3rd party: $THIRD_PARTY_DIR" || fail "third_party mancante: $THIRD_PARTY_DIR"
[[ -f "$CONFIG_GENIE" ]]     && ok "Config   : $CONFIG_GENIE" || fail "genie_config.json mancante: $CONFIG_GENIE"
[[ -f "$CONFIG_HTP" ]]       && ok "HTP cfg  : $CONFIG_HTP" || fail "htp_backend_ext_config.json mancante: $CONFIG_HTP"

if [[ -f "$CONFIG_GENIE" ]]; then
    if grep -q '"longcontext"' "$CONFIG_GENIE"; then
        ok "Workaround 'longcontext' presente in genie_config.json."
    else
        warn "'longcontext' assente in genie_config.json (necessario su QAIRT 2.50.0 per evitare bug reset KV)."
    fi
fi

section "4. COMPILATORE NDK & LIBRERIE GENIE"
find_ndk_clang
[[ -n "$NDK_CLANG" && -x "$NDK_CLANG" ]] && ok "NDK Clang: $NDK_CLANG" || fail "aarch64-linux-android28-clang++ non trovato."

find_genie
[[ -n "$GENIE_INC" ]] && ok "Genie Include: $GENIE_INC" || fail "GenieDialog.h non trovato."
if [[ -n "$GENIE_LIB" ]]; then
    ok "Genie Library: $GENIE_LIB"
    if command -v readelf >/dev/null 2>&1; then
        if readelf -d "$GENIE_LIB/libGenie.so" 2>/dev/null | grep -q "libc++_shared.so"; then
            warn "libGenie.so linka libc++_shared.so (verificare compatibilità STL)."
        else
            ok "libGenie.so non linka libc++_shared.so (-static-libstdc++ sicuro)."
        fi
    fi
else
    fail "libGenie.so non trovata."
fi

section "5. DISPOSITIVO ANDROID (SOLA LETTURA)"
check_adb_device 0
if [[ "$ADB_AVAILABLE" -eq 1 ]]; then
    if [[ "$DEVICE_READY" -eq 1 ]]; then
        ok "Dispositivo pronto: $DEVICE_SERIAL ($DEVICE_ABI)"
    elif [[ "$DEVICE_COUNT" -gt 1 ]]; then
        warn "Più dispositivi collegati ($DEVICE_COUNT): imposta ANDROID_SERIAL per il deploy."
        echo "$ADB_OUTPUT"
    else
        warn "Nessun dispositivo ADB autorizzato al momento."
    fi
fi

section "6. BINARIO LOCALE & STATO LAN"
if [[ -s "$OUTPUT" ]]; then
    ok "Binario compilato: $OUTPUT ($(du -h "$OUTPUT" | awk '{print $1}'))"
else
    warn "Binario non ancora compilato in $OUTPUT"
fi

if command -v curl >/dev/null 2>&1; then
    if HEALTH_JSON=$(curl -sf --max-time 2 "http://$PAD_IP:$PAD_PORT/health" 2>/dev/null); then
        ok "Server LAN attivo su http://$PAD_IP:$PAD_PORT -> $HEALTH_JSON"
    else
        info "Server LAN non raggiungibile su http://$PAD_IP:$PAD_PORT (normale se spento)."
    fi
fi

section "RIEPILOGO FINALE"
echo "Errori : $ERRORS | Avvisi : $WARNINGS"
if [[ "$ERRORS" -gt 0 ]]; then
    echo -e "${RED}VERIFICA FALLITA${NC}"
    exit 1
elif [[ "$WARNINGS" -gt 0 ]]; then
    echo -e "${YELLOW}VERIFICA COMPLETATA CON AVVISI${NC}"
else
    echo -e "${GREEN}AMBIENTE COMPLETAMENTE VERIFICATO${NC}"
fi
