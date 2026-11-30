# configs/clients/

## Cosa si fa qui
Raccoglie gli snippet e le istruzioni pronte per collegare i client AI in LAN al server sul OnePlus Pad 2 (`http://<IP_PAD>:8080/v1`, model ID `qwen3-4b-instruct-2507-npu`, context `4096`).

## Cosa va messo qui
- `continue.json`: configurazione provider OpenAI-compatible per Continue (VS Code).
- `cline.md` / `cursor.md` / `alpaca.md`: parametri consigliati (Base URL, API key fittizia, context length `4096`, timeout/streaming).
