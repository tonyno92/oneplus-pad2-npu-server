#!/system/bin/sh
DIR="/data/local/tmp/npu_llm"
cd "$DIR" || exit 1
if [ -f server.pid ] && kill -0 "$(cat server.pid)" 2>/dev/null; then
  echo "SERVER: RUNNING (PID=$(cat server.pid))"
else
  echo "SERVER: STOPPED"
fi
echo "Doze enabled: $(dumpsys deviceidle enabled 2>/dev/null | tr '\n' ' ')"
echo "wifi_sleep_policy: $(settings get global wifi_sleep_policy 2>/dev/null)"
if [ -f server.log ]; then
  echo "--- Ultimi log ---"
  tail -n 10 server.log
fi
