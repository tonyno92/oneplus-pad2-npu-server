# scripts/device/

## Cosa si fa qui
Contiene gli script shell copiati in `/data/local/tmp/npu_llm/` e eseguiti direttamente sul OnePlus Pad 2 (via `adb shell`) per gestire il ciclo di vita del demone NPU senza permessi root.

## Cosa contiene
- `start_server.sh`: salva lo stato energetico originale in `.orig_power_state`, disabilita Doze e imposta `wifi_sleep_policy=2`, avvia `npu-openai-server` staccato (`setsid`) con log in `server.log`.
- `stop_server.sh`: arresta pulitamente il demone (`SIGTERM` -> `GenieDialog_free`, fallback `SIGKILL`) e ripristina Doze/Wi-Fi originali.
- `status_server.sh`: mostra stato del processo, impostazioni Doze/Wi-Fi e ultime righe di `server.log`.
