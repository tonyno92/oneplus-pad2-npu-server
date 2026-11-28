#!/usr/bin/env bash
# ==========================================================
# NPU OPENAI SERVER - SUITE TEST API & REGRESSIONE
# Uso: ./scripts/test_api.sh [--ip IP] [--port PORT] [--skip-stop-test]
# ==========================================================

set -Eeuo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

RUN_STOP_TEST=1

while [[ $# -gt 0 ]]; do
    case "$1" in
        --ip)             PAD_IP="$2"; shift ;;
        --port)           PAD_PORT="$2"; shift ;;
        --skip-stop-test) RUN_STOP_TEST=0 ;;
        -h|--help)
            echo "Uso: $0 [--ip IP] [--port PORT] [--skip-stop-test]"
            exit 0
            ;;
        *) abort "Opzione non riconosciuta: $1" ;;
    esac
    shift
done

BASE_URL="http://$PAD_IP:$PAD_PORT"
TMP_DIR=$(mktemp -d)
trap 'rm -rf "$TMP_DIR"' EXIT

for CMD in curl python3; do
    command -v "$CMD" >/dev/null 2>&1 || abort "Richiesto '$CMD' per eseguire i test."
done

echo "=================================================="
echo "       NPU OPENAI SERVER - API TEST SUITE"
echo "=================================================="
echo "Target: $BASE_URL"

section "1. GET /health & /v1/models"
HEALTH=$(curl -sf --max-time 5 "$BASE_URL/health") || abort "Server non raggiungibile su $BASE_URL/health"
ok "/health -> $HEALTH"

MODELS=$(curl -sf --max-time 5 "$BASE_URL/v1/models") || abort "Errore su /v1/models"
python3 - "$MODELS" "$MODEL_ID" <<'PY'
import json, sys
data = json.loads(sys.argv[1])
ids = [m["id"] for m in data.get("data", [])]
assert sys.argv[2] in ids, f"Modello {sys.argv[2]} assente in {ids}"
print("[OK] Modelli esposti:", ids)
PY

section "2. POST /v1/chat/completions (stream: false + greedy)"
SYNC_RESP=$(curl -sf --max-time 60 -X POST "$BASE_URL/v1/chat/completions" \
    -H "Content-Type: application/json" \
    -d "{
      \"model\": \"$MODEL_ID\",
      \"messages\": [
        {\"role\": \"system\", \"content\": \"Rispondi in una frase.\"},
        {\"role\": \"user\", \"content\": \"Quanto fa 7 * 8?\"}
      ],
      \"temperature\": 0,
      \"max_tokens\": 64,
      \"stream\": false
    }") || abort "Richiesta sync fallita."

python3 - "$SYNC_RESP" <<'PY'
import json, sys
r = json.loads(sys.argv[1])
msg = r["choices"][0]["message"]["content"]
u = r["usage"]
assert "56" in msg, f"Risposta inattesa: {msg}"
print(f"[OK] Sync OK | prompt={u['prompt_tokens']} comp={u['completion_tokens']} | text={msg!r}")
PY

section "3. POST /v1/chat/completions (stream: true SSE + UTF-8)"
curl -sfN --max-time 60 -X POST "$BASE_URL/v1/chat/completions" \
    -H "Content-Type: application/json" \
    -d "{
      \"model\": \"$MODEL_ID\",
      \"messages\": [
        {\"role\": \"user\", \"content\": \"Rispondi solo con: Ciao ✅ perché funziona!\"}
      ],
      \"temperature\": 0.2,
      \"max_tokens\": 64,
      \"stream\": true
    }" > "$TMP_DIR/sse.out" || abort "Richiesta SSE fallita."

python3 - "$TMP_DIR/sse.out" <<'PY'
import json, sys
lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
chunks = [l[6:] for l in lines if l.startswith("data: ")]
assert chunks and chunks[-1] == "[DONE]", f"Manca [DONE] finale: {chunks[-3:]}"
text = ""
for c in chunks[:-1]:
    obj = json.loads(c)
    if obj.get("choices"):
        text += obj["choices"][0].get("delta", {}).get("content", "")
assert "<|im_end|>" not in text, f"Trapelato <|im_end|> in SSE: {text!r}"
print(f"[OK] SSE UTF-8 OK | text={text!r}")
PY

section "4. TEST REGRESSIONE KV MULTI-TURNO (>400 tok -> turno seguente)"
BIG_USER=$(python3 -c 'print("Ripeti e commenta brevemente questi punti: " + " ".join([f"voce_{i}" for i in range(250)]))')
TURN1=$(curl -sf --max-time 120 -X POST "$BASE_URL/v1/chat/completions" \
    -H "Content-Type: application/json" \
    -d "{
      \"model\": \"$MODEL_ID\",
      \"messages\": [{\"role\": \"user\", \"content\": \"Scrivi un elenco numerato da 1 a 80 con una breve parola per riga.\"}],
      \"temperature\": 0.3,
      \"max_tokens\": 500,
      \"stream\": false
    }") || abort "Multi-turno Step 1 fallito."

ASSISTANT_BIG=$(python3 - "$TURN1" <<'PY'
import json, sys
r = json.loads(sys.argv[1])
print(json.dumps(r["choices"][0]["message"]["content"]))
PY
)

TURN2=$(curl -sf --max-time 120 -X POST "$BASE_URL/v1/chat/completions" \
    -H "Content-Type: application/json" \
    -d "{
      \"model\": \"$MODEL_ID\",
      \"messages\": [
        {\"role\": \"user\", \"content\": \"Scrivi un elenco numerato da 1 a 80.\"},
        {\"role\": \"assistant\", \"content\": $ASSISTANT_BIG},
        {\"role\": \"user\", \"content\": \"$BIG_USER\"}
      ],
      \"temperature\": 0.3,
      \"max_tokens\": 64,
      \"stream\": false
    }") || abort "Multi-turno Step 2 fallito (possibile regressione KV!)."

python3 - "$TURN2" <<'PY'
import json, sys
r = json.loads(sys.argv[1])
print(f"[OK] Multi-turno KV OK | prompt_tokens={r['usage']['prompt_tokens']} comp={r['usage']['completion_tokens']}")
PY

if [[ "$RUN_STOP_TEST" -eq 1 ]]; then
    section "5. TEST REGRESSIONE STOP/ABORT IN STREAMING (Bug #3)"
    info "Avvio stream lungo e interruzione forzata dopo 2.5s (simula tasto Stop)..."
    set +e
    curl -sN --max-time 2.5 -X POST "$BASE_URL/v1/chat/completions" \
        -H "Content-Type: application/json" \
        -d "{
          \"model\": \"$MODEL_ID\",
          \"messages\": [{\"role\": \"user\", \"content\": \"Racconta una storia lunghissima in 500 parole.\"}],
          \"temperature\": 0.7,
          \"max_tokens\": 400,
          \"stream\": true
        }" > "$TMP_DIR/abort_sse.out"
    CURL_RC=$?
    set -e
    info "Stream interrotto (curl exit=$CURL_RC, byte ricevuti=$(wc -c < "$TMP_DIR/abort_sse.out")). Attesa 1.5s..."
    sleep 1.5

    info "Invio richiesta di verifica post-Stop (timeout 20s)..."
    POST_STOP=$(curl -sf --max-time 20 -X POST "$BASE_URL/v1/chat/completions" \
        -H "Content-Type: application/json" \
        -d "{
          \"model\": \"$MODEL_ID\",
          \"messages\": [{\"role\": \"user\", \"content\": \"Rispondi solo OK.\"}],
          \"temperature\": 0,
          \"max_tokens\": 16,
          \"stream\": false
        }" 2>&1) || {
            fail "BUG #3 RIPRODOTTO: il server non risponde più dopo lo Stop in streaming!"
            warn "Controlla i log sul tablet: adb shell tail -n 50 $DEVICE_DIR/server.log"
            exit 1
        }
    ok "Recovery post-Stop riuscito -> $POST_STOP"
fi

echo
ok "TUTTI I TEST COMPLETATI CON SUCCESSO!"
