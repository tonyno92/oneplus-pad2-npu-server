# configs/

## Cosa si fa qui
Contiene i file di configurazione **canonici e versionati su Git** per il runtime Qualcomm QNN/Genie e per i client IDE/LAN. È la fonte da cui `scripts/deploy.sh` invia le configurazioni al OnePlus Pad 2 (`/data/local/tmp/npu_llm/`).

## Cosa contiene / Cosa va messo qui
- `genie_config.json`: configurazione orchestratore `libGenie.so` (`Qwen3-4B`, contesto `4096`, `sampler`, blocco `longcontext` `sliding-window` per workaround bug KV `reset()`, backend `QnnHtp` NPU-only e lista dei 4 shard `.bin`).
- `htp_backend_ext_config.json`: tuning hardware Hexagon V75 (`soc_model: 57`, `dsp_arch: "v75"`, `perf_profile: "burst"`, `rpc_control_latency: 100`).
- `clients/`: template di configurazione pronti per i client esterni (VS Code, Continue, Cline, Cursor, Alpaca).
