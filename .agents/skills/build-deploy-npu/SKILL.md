---
name: build-deploy-npu
description: Compila npu-openai-server per Android ARM64 con NDK r30, trasferisce su OnePlus Pad 2 via ADB e riavvia il demone NPU.
---

# Skill: Build & Deploy su OnePlus Pad 2

## Prerequisiti
- Eseguire sempre prima un controllo in sola lettura:
  `./scripts/check_deploy.sh`

## Procedura Standard (Build + Deploy + Restart)
1. Compila e verifica ELF AArch64:
   `./scripts/build.sh`
   *(Aggiungi `--smoke` per compilare anche `tests/smoke/test_genie_link.cpp`, o `--clean` per rebuild pulito.)*
2. Esegui deploy non-interattivo su `/data/local/tmp/npu_llm/` con riavvio del demone e attesa `/health`:
   `./scripts/deploy.sh -y --restart`
   *(Oppure in un comando unico: `./scripts/build_deploy.sh -y --restart`)*

## Tablet Nuovo / Ripristino Librerie
- Se il tablet non ha ancora i `.bin` o le `.so` QAIRT:
  `./scripts/setup_env.sh --push-runtime`
  `./scripts/deploy.sh -y --with-model --restart`

## Verifica Post-Deploy
- Controlla stato sul device:
  `adb shell "sh /data/local/tmp/npu_llm/status_server.sh"`
- Leggi i log in caso di errore avvio o inferenza:
  `adb shell "tail -n 80 /data/local/tmp/npu_llm/server.log"`
