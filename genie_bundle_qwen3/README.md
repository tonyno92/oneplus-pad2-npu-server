# genie_bundle_qwen3/

## Cosa si fa qui
Raccoglie il bundle completo del modello `Qwen3-4B-Instruct-2507` (`W4A16`) compilato AOT per Hexagon V75 (`SM8650`).

## Cosa contiene / Cosa va messo qui
- **Tracciati su Git:** `tokenizer.json` (~11 MB), `vocab.json`, `merges.txt`, `added_tokens.json`, `special_tokens_map.json`, `tokenizer_config.json`.
- **Esclusi da Git (`.bin` > 100 MB):**
  - `qwen3_4b_instruct_2507_part1_of_4.bin` (743 MB)
  - `qwen3_4b_instruct_2507_part2_of_4.bin` (632 MB)
  - `qwen3_4b_instruct_2507_part3_of_4.bin` (632 MB)
  - `qwen3_4b_instruct_2507_part4_of_4.bin` (1011 MB)

## Come popolare i .bin su una nuova macchina
Scaricarli dalle GitHub Releases con `./scripts/setup_env.sh --release-tag <TAG>` oppure rigenerarli tramite `scripts/model/link_and_download.py`. Per inviarli al tablet: `./scripts/deploy.sh --with-model`.
