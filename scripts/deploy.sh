#!/usr/bin/env bash
# ==========================================================
# QNN / QAIRT - DEPLOY SU ONEPLUS PAD 2 VIA ADB
# Uso: ./scripts/deploy.sh [-y|--yes] [--restart] [--with-model]
# ==========================================================

set -Eeuo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

AUTO_YES=0
DO_RESTART=0
WITH_MODEL=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        -y|--yes)    AUTO_YES=1 ;;
        --restart)   DO_RESTART=1 ;;
        --with-model) WITH_MODEL=1 ;;
        -h|--help)
            echo "Uso: $0 [-y|--yes] [--restart] [--with-model]"
            echo "  -y, --yes     Salta la conferma interattiva"
            echo "  --restart     Ferma e riavvia il server sul tablet dopo il push"
            echo "  --with-model  Invia anche i .bin e tokenizer.json da genie_bundle_qwen3/"
            exit 0
            ;;
        *) abort "Opzione non riconosciuta: $1" ;;
    esac
    shift
done

CURRENT_STEP="inizializzazione deploy"
trap 'RC=$?; fail "Deploy fallito durante: $CURRENT_STEP (codice: $RC)"; exit "$RC"' ERR
trap 'warn "Deploy interrotto dall utente."; exit 130' INT

echo "=================================================="
echo "           QNN / QAIRT - DEPLOY ANDROID"
echo "=================================================="
echo "Binario      : $OUTPUT"
echo "Config Genie : $CONFIG_GENIE"
echo "Config HTP   : $CONFIG_HTP"
echo "Destinazione : $DEVICE_DIR"

CURRENT_STEP="verifica file locali"
section "1. VERIFICA FILE LOCALI"

[[ -s "$OUTPUT" ]]       || abort "Binario mancante o vuoto: $OUTPUT (esegui prima ./scripts/build.sh)"
[[ -f "$CONFIG_GENIE" ]] || abort "genie_config.json mancante: $CONFIG_GENIE"
[[ -f "$CONFIG_HTP" ]]   || abort "htp_backend_ext_config.json mancante: $CONFIG_HTP"

if command -v readelf >/dev/null 2>&1; then
    readelf -h "$OUTPUT" | grep -q "AArch64" || abort "Binario non AArch64: $OUTPUT"
fi
ok "Artefatti locali pronti."

CURRENT_STEP="rilevamento dispositivo ADB"
section "2. DISPOSITIVO ANDROID"

find_adb
[[ "$ADB_AVAILABLE" -eq 1 ]] || abort "ADB non trovato."
check_adb_device 1

[[ "$DEVICE_READY" -eq 1 ]] || abort "Nessun dispositivo univoco/autorizzato collegato.\n$ADB_OUTPUT"
[[ "$DEVICE_ABI" == "arm64-v8a" ]] || abort "ABI incompatibile ($DEVICE_ABI != arm64-v8a)"
ok "Dispositivo: $DEVICE_SERIAL ($DEVICE_ABI)"

if [[ "$AUTO_YES" -eq 0 ]]; then
    echo
    read -r -p "Procedere con il push su $DEVICE_SERIAL ($DEVICE_DIR)? [s/N]: " CHOICE
    case "${CHOICE,,}" in
        s|si|sì|y|yes) ;;
        *) info "Deploy annullato."; exit 0 ;;
    esac
fi

CURRENT_STEP="creazione directory remota"
section "3. TRASFERIMENTO SU DEVICE"

"$ADB" -s "$DEVICE_SERIAL" shell mkdir -p "$DEVICE_DIR"

# Se --restart e' attivo, ferma prima il demone cosi il binario non e' in uso
if [[ "$DO_RESTART" -eq 1 ]]; then
    if "$ADB" -s "$DEVICE_SERIAL" shell "test -x '$DEVICE_DIR/stop_server.sh'" 2>/dev/null; then
        info "Arresto istanza precedente sul tablet..."
        "$ADB" -s "$DEVICE_SERIAL" shell "sh '$DEVICE_DIR/stop_server.sh'" || true
    else
        "$ADB" -s "$DEVICE_SERIAL" shell "pkill -f npu-openai-server || true"
    fi
fi

"$ADB" -s "$DEVICE_SERIAL" push "$OUTPUT" "$DEVICE_DIR/"
"$ADB" -s "$DEVICE_SERIAL" push "$CONFIG_GENIE" "$DEVICE_DIR/"
"$ADB" -s "$DEVICE_SERIAL" push "$CONFIG_HTP" "$DEVICE_DIR/"
ok "Binario e configurazioni JSON trasferiti."

if [[ -d "$DEVICE_SCRIPTS_DIR" ]]; then
    for S in start_server.sh stop_server.sh status_server.sh; do
        if [[ -f "$DEVICE_SCRIPTS_DIR/$S" ]]; then
            "$ADB" -s "$DEVICE_SERIAL" push "$DEVICE_SCRIPTS_DIR/$S" "$DEVICE_DIR/"
        fi
    done
    ok "Script di gestione device aggiornati."
fi

if [[ "$WITH_MODEL" -eq 1 ]]; then
    CURRENT_STEP="trasferimento shard modello"
    section "4. TRASFERIMENTO BUNDLE MODELLO (.bin + tokenizer)"
    [[ -d "$BUNDLE_DIR" ]] || abort "Bundle dir mancante: $BUNDLE_DIR"
    "$ADB" -s "$DEVICE_SERIAL" push "$BUNDLE_DIR/"*.bin "$DEVICE_DIR/"
    "$ADB" -s "$DEVICE_SERIAL" push "$BUNDLE_DIR/tokenizer.json" "$DEVICE_DIR/"
    ok "Bundle modello trasferito."
fi

CURRENT_STEP="permessi e verifica"
section "5. PERMESSI E VERIFICA FINALE"

"$ADB" -s "$DEVICE_SERIAL" shell "chmod +x '$DEVICE_DIR/npu-openai-server' '$DEVICE_DIR/'*.sh 2>/dev/null || chmod +x '$DEVICE_DIR/npu-openai-server'"
"$ADB" -s "$DEVICE_SERIAL" shell ls -lh "$DEVICE_DIR/npu-openai-server" "$DEVICE_DIR/genie_config.json" "$DEVICE_DIR/htp_backend_ext_config.json"

if [[ "$DO_RESTART" -eq 1 ]]; then
    CURRENT_STEP="riavvio demone su tablet"
    section "6. RIAVVIO SERVER NPU"
    if "$ADB" -s "$DEVICE_SERIAL" shell "test -x '$DEVICE_DIR/start_server.sh'" 2>/dev/null; then
        "$ADB" -s "$DEVICE_SERIAL" shell "sh '$DEVICE_DIR/start_server.sh'"
        info "Attesa caricamento shard NPU (~4-6s)..."
        for i in $(seq 1 15); do
            if curl -sf --max-time 2 "http://$PAD_IP:$PAD_PORT/health" >/dev/null 2>&1; then
                ok "Server online su http://$PAD_IP:$PAD_PORT/health"
                break
            fi
            sleep 1
            if [[ "$i" -eq 15 ]]; then
                warn "Server avviato ma /health non ancora raggiungibile su http://$PAD_IP:$PAD_PORT (controlla server.log)."
            fi
        done
    else
        warn "start_server.sh non presente in $DEVICE_DIR: avvio manuale richiesto."
    fi
fi

echo
ok "Deploy completato."
