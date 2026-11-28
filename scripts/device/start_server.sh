#!/system/bin/sh
DIR="/data/local/tmp/npu_llm"
STATE_FILE="$DIR/.orig_power_state"
cd "$DIR" || exit 1

if [ -f server.pid ]; then
  OLD_PID=$(cat server.pid)
  if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
    echo "Server gia attivo (PID=$OLD_PID)."
    exit 0
  fi
  rm -f server.pid
fi

# 1) Backup stato originale + modalita server (Doze OFF, Wi-Fi sempre attivo)
if [ ! -f "$STATE_FILE" ]; then
  ORIG_WIFI=$(settings get global wifi_sleep_policy 2>/dev/null)
  ORIG_IDLE=$(dumpsys deviceidle enabled 2>/dev/null | head -n 1 | tr -d '\r')
  {
    echo "ORIG_WIFI=$ORIG_WIFI"
    echo "ORIG_IDLE=$ORIG_IDLE"
  } > "$STATE_FILE"
  echo "[Power] Backup originale salvato (wifi=$ORIG_WIFI, doze=$ORIG_IDLE)"
fi

dumpsys deviceidle disable >/dev/null 2>&1
settings put global wifi_sleep_policy 2
echo "[Power] Modalita server attiva (Doze=OFF, wifi_sleep_policy=2)"

# 2) Avvio demone NPU in background scollegato dal terminale
export LD_LIBRARY_PATH="$DIR"
export ADSP_LIBRARY_PATH="$DIR"

if command -v setsid >/dev/null 2>&1; then
  setsid ./npu-openai-server genie_config.json 8080 </dev/null >server.log 2>&1 &
else
  ./npu-openai-server genie_config.json 8080 </dev/null >server.log 2>&1 &
fi

echo $! > server.pid
echo "[Server] Avviato in background (PID=$(cat server.pid)). Attendi ~5s per il caricamento dei 3.02 GB..."
