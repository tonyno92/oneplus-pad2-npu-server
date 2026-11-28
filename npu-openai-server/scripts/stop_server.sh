#!/system/bin/sh
DIR="/data/local/tmp/npu_llm"
STATE_FILE="$DIR/.orig_power_state"
cd "$DIR" || exit 1

# 1) Arresto pulito del demone (lascia il tempo a GenieDialog_free)
if [ -f server.pid ]; then
  PID=$(cat server.pid)
  if [ -n "$PID" ] && kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
    i=0
    while [ $i -lt 10 ] && kill -0 "$PID" 2>/dev/null; do
      sleep 1
      i=$((i + 1))
    done
    if kill -0 "$PID" 2>/dev/null; then
      kill -9 "$PID" 2>/dev/null
    fi
    echo "[Server] Fermato (PID=$PID)."
  else
    echo "[Server] Processo non attivo (PID=$PID)."
  fi
  rm -f server.pid
else
  echo "[Server] Nessun server.pid trovato."
fi

# 2) Ripristino impostazioni originali di sistema
if [ -f "$STATE_FILE" ]; then
  ORIG_WIFI=$(grep '^ORIG_WIFI=' "$STATE_FILE" | cut -d'=' -f2-)
  ORIG_IDLE=$(grep '^ORIG_IDLE=' "$STATE_FILE" | cut -d'=' -f2-)

  if [ "$ORIG_IDLE" = "0" ]; then
    echo "[Power] Doze era gia disattivato in origine."
  else
    dumpsys deviceidle enable >/dev/null 2>&1
    dumpsys deviceidle enable all >/dev/null 2>&1 || true
  fi

  if [ -z "$ORIG_WIFI" ] || [ "$ORIG_WIFI" = "null" ]; then
    settings delete global wifi_sleep_policy >/dev/null 2>&1
  else
    settings put global wifi_sleep_policy "$ORIG_WIFI"
  fi

  rm -f "$STATE_FILE"
  echo "[Power] Stato originale ripristinato (Doze=$(dumpsys deviceidle enabled 2>/dev/null | tr '\n' ' '), wifi_sleep_policy=$(settings get global wifi_sleep_policy 2>/dev/null))"
else
  echo "[Power] Nessun backup .orig_power_state trovato (nessuna modifica di sistema da ripristinare)."
fi
