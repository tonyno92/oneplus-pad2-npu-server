---
name: inspect-qairt-sdk
description: Verifica firme C, enum, validazioni JSON e meccanismi interni di Genie/QNN direttamente nei sorgenti QAIRT 2.50.0.260828 invece di fare ipotesi.
---

# Skill: Ispezione Sorgenti QAIRT SDK 2.50.0.260828

Quando hai dubbi su API Genie, sampler, tokenizer, stop sequence, abort o KV cache:

## Percorsi Chiave
- Header C pubblici: `qairt/2.50.0.260828/include/Genie/` (`GenieDialog.h`, `GenieSampler.h`, `GenieTokenizer.h`, `GenieCommon.h`)
- Wrapper C++ API: `qairt/2.50.0.260828/examples/Genie/Genie/src/` (`GenieDialog.cpp`, `Dialog.cpp`, `Sampler.cpp`)
- Motore interno Qualla: `qairt/2.50.0.260828/examples/Genie/Genie/src/qualla/`
  - Dialoghi: `dialog.cpp`, `dialogs/basic.cpp`
  - Engine & Scheduler: `engine.cpp`, `engines/inference-scheduler.cpp`, `engines/qnn-htp.cpp`, `engines/qnn-htp/nsp-model.cpp`
  - KV Cache: `engines/qnn-htp/KVCache/kvmanager.cpp`, `context-manager.cpp`, `native-kv.cpp`

## Comandi Rapidi di Ricerca
```bash
QSDK="qairt/2.50.0.260828"
grep -rn -C 10 "<SIMBOLO>" "$QSDK/include/Genie/" "$QSDK/examples/Genie/Genie/src/"
```

Regola d'oro: verifica sempre lo schema JSON in `Dialog.cpp` / `Sampler.cpp` prima di modificare `configs/genie_config.json` o chiamate `createFromJson` in `src/npu-openai-server.cpp`.
