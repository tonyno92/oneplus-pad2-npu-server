---
name: test-openai-api
description: Esegue test end-to-end HTTP, SSE UTF-8, multi-turno KV e regressione Stop/Abort sul server NPU in LAN.
---

# Skill: Test API OpenAI & Diagnostica Log

## Suite Automatica
1. Assicurati che il server sia attivo (`./scripts/check_deploy.sh` verifica anche `/health` in LAN).
2. Lancia la suite completa:
   `./scripts/test_api.sh`
   *(Per cambiare IP/porta: `./scripts/test_api.sh --ip <IP> --port 8080`; per saltare il test di abort: `--skip-stop-test`.)*

## Cosa Verifica `test_api.sh`
1. `GET /health` e `GET /v1/models` (`qwen3-4b-instruct-2507-npu`).
2. `POST /v1/chat/completions` con `stream: false` e `temperature: 0` (greedy).
3. `POST /v1/chat/completions` con `stream: true` (SSE + caratteri UTF-8 multi-byte `✅` / accenti + assenza `<|im_end|>` + `data: [DONE]`).
4. Test multi-turno KV (risposta >400 token seguita da nuovo prompt lungo, verifica assenza errori `KV$ exceeded budget`).
5. Test regressione **Bug #3 (Stop/Abort)**: interrompe uno stream SSE dopo 2.5s e verifica che la richiesta successiva risponda entro 20s.

## Raccolta Diagnostica su Fallimento
```bash
adb shell "tail -n 100 /data/local/tmp/npu_llm/server.log"
curl -s "http://${PAD_IP:-192.168.10.166}:8080/health"
```
Cerca nel log le righe `[Chat]`, `[KV/Pre]`, `[KV/SSE]`, `[Query/SSE]` e `[Genie/ERR]`.
