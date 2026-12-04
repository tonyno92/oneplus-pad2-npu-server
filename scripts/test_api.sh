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


section "6. TEST TOOL CALLS (sync, SSE parallelo, round-trip role: tool, tool_choice: none)"
TC_SYNC=$(curl -sf --max-time 60 -X POST "$BASE_URL/v1/chat/completions" \
    -H "Content-Type: application/json" \
    -d "{
      \"model\": \"$MODEL_ID\",
      \"temperature\": 0,
      \"stream\": false,
      \"tools\": [{
        \"type\": \"function\",
        \"function\": {
          \"name\": \"get_weather\",
          \"description\": \"Restituisce il meteo attuale per una città\",
          \"parameters\": {
            \"type\": \"object\",
            \"properties\": {\"city\": {\"type\": \"string\"}},
            \"required\": [\"city\"]
          }
        }
      }],
      \"messages\": [{\"role\": \"user\", \"content\": \"Che tempo fa oggi a Roma?\"}]
    }") || abort "Tool call sync fallita."

python3 - "$TC_SYNC" <<'PY'
import json, sys
r = json.loads(sys.argv[1])
c = r["choices"][0]
msg = c["message"]
assert c["finish_reason"] == "tool_calls", f"finish_reason inatteso: {c['finish_reason']}"
assert msg.get("content") is None, f"content non null: {msg.get('content')!r}"
tcs = msg.get("tool_calls", [])
assert len(tcs) == 1, f"Attesa 1 tool_call, trovate {len(tcs)}: {tcs}"
tc = tcs[0]
assert tc["id"].startswith("call_"), f"id non valido: {tc['id']}"
assert tc["type"] == "function"
assert tc["function"]["name"] == "get_weather"
args = json.loads(tc["function"]["arguments"])
assert args.get("city", "").lower() == "roma", f"Argomenti inattesi: {args}"
print(f"[OK] 6a Sync single tool_call OK | id={tc['id']} args={args}")
PY

curl -sfN --max-time 60 -X POST "$BASE_URL/v1/chat/completions" \
    -H "Content-Type: application/json" \
    -d "{
      \"model\": \"$MODEL_ID\",
      \"temperature\": 0,
      \"stream\": true,
      \"stream_options\": {\"include_usage\": true},
      \"tool_choice\": \"required\",
      \"tools\": [{
        \"type\": \"function\",
        \"function\": {
          \"name\": \"get_weather\",
          \"description\": \"Restituisce il meteo attuale per una città\",
          \"parameters\": {
            \"type\": \"object\",
            \"properties\": {\"city\": {\"type\": \"string\"}},
            \"required\": [\"city\"]
          }
        }
      }],
      \"messages\": [{\"role\": \"user\", \"content\": \"Confronta il meteo di Roma e Torino chiamando get_weather per entrambe.\"}]
    }" > "$TMP_DIR/tc_sse.out" || abort "Tool call SSE parallela fallita."

python3 - "$TMP_DIR/tc_sse.out" <<'PY'
import json, sys
lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
chunks = [l[6:] for l in lines if l.startswith("data: ")]
assert chunks and chunks[-1] == "[DONE]", f"Manca [DONE] finale: {chunks[-3:]}"
agg = {}
content_acc = ""
finish_reason = None
for raw in chunks[:-1]:
    obj = json.loads(raw)
    if not obj.get("choices"):
        continue
    ch = obj["choices"][0]
    if ch.get("finish_reason") is not None:
        finish_reason = ch["finish_reason"]
    delta = ch.get("delta", {})
    if delta.get("content"):
        content_acc += delta["content"]
    for tc in delta.get("tool_calls", []):
        idx = tc["index"]
        slot = agg.setdefault(idx, {"id": "", "type": "", "name": "", "arguments": ""})
        if tc.get("id"):
            slot["id"] += tc["id"]
        if tc.get("type"):
            slot["type"] += tc["type"]
        fn = tc.get("function", {})
        if fn.get("name"):
            slot["name"] += fn["name"]
        if fn.get("arguments"):
            slot["arguments"] += fn["arguments"]

assert "<tool_call>" not in content_acc and "</tool_call>" not in content_acc, f"Tag trapelato in content: {content_acc!r}"
assert finish_reason == "tool_calls", f"finish_reason SSE inatteso: {finish_reason}"
assert len(agg) == 2, f"Attese 2 tool_calls parallele in SSE, trovate {len(agg)}: {agg}"
cities = []
for idx in sorted(agg):
    slot = agg[idx]
    assert slot["id"].startswith("call_"), f"id non valido: {slot}"
    assert slot["name"] == "get_weather"
    cities.append(json.loads(slot["arguments"]).get("city", "").lower())
assert "roma" in cities and "torino" in cities, f"Città attese Roma/Torino, trovate: {cities}"
print(f"[OK] 6b SSE parallel tool_calls OK | cities={cities}")
PY

TC_ROUNDTRIP=$(curl -sf --max-time 60 -X POST "$BASE_URL/v1/chat/completions" \
    -H "Content-Type: application/json" \
    -d "{
      \"model\": \"$MODEL_ID\",
      \"temperature\": 0.2,
      \"stream\": false,
      \"tools\": [{
        \"type\": \"function\",
        \"function\": {
          \"name\": \"get_weather\",
          \"description\": \"Restituisce il meteo attuale per una città\",
          \"parameters\": {
            \"type\": \"object\",
            \"properties\": {\"city\": {\"type\": \"string\"}},
            \"required\": [\"city\"]
          }
        }
      }],
      \"messages\": [
        {\"role\": \"user\", \"content\": \"Confronta il meteo di Roma e Torino.\"},
        {
          \"role\": \"assistant\",
          \"content\": null,
          \"tool_calls\": [
            {\"id\": \"call_001\", \"type\": \"function\", \"function\": {\"name\": \"get_weather\", \"arguments\": \"{\\\"city\\\":\\\"Roma\\\"}\"}},
            {\"id\": \"call_002\", \"type\": \"function\", \"function\": {\"name\": \"get_weather\", \"arguments\": \"{\\\"city\\\":\\\"Torino\\\"}\"}}
          ]
        },
        {\"role\": \"tool\", \"tool_call_id\": \"call_001\", \"content\": \"{\\\"city\\\":\\\"Roma\\\",\\\"temp_c\\\":22,\\\"condition\\\":\\\"soleggiato\\\"}\"},
        {\"role\": \"tool\", \"tool_call_id\": \"call_002\", \"content\": \"{\\\"city\\\":\\\"Torino\\\",\\\"temp_c\\\":14,\\\"condition\\\":\\\"nuvoloso\\\"}\"}
      ]
    }") || abort "Tool round-trip fallito."

python3 - "$TC_ROUNDTRIP" <<'PY'
import json, sys
r = json.loads(sys.argv[1])
c = r["choices"][0]
txt = c["message"].get("content") or ""
assert c["finish_reason"] == "stop", f"finish_reason inatteso: {c['finish_reason']}"
assert "22" in txt and "14" in txt, f"Valori tool_response assenti in risposta: {txt!r}"
print(f"[OK] 6c Round-trip role=tool OK | text={txt!r}")
PY

TC_NONE=$(curl -sf --max-time 60 -X POST "$BASE_URL/v1/chat/completions" \
    -H "Content-Type: application/json" \
    -d "{
      \"model\": \"$MODEL_ID\",
      \"temperature\": 0,
      \"stream\": false,
      \"tool_choice\": \"none\",
      \"tools\": [{
        \"type\": \"function\",
        \"function\": {
          \"name\": \"get_weather\",
          \"description\": \"Restituisce il meteo attuale per una città\",
          \"parameters\": {
            \"type\": \"object\",
            \"properties\": {\"city\": {\"type\": \"string\"}},
            \"required\": [\"city\"]
          }
        }
      }],
      \"messages\": [{\"role\": \"user\", \"content\": \"Spiegami in una frase che cos'è la NPU.\"}]
    }") || abort "Tool choice none fallito."

python3 - "$TC_NONE" <<'PY'
import json, sys
r = json.loads(sys.argv[1])
c = r["choices"][0]
msg = c["message"]
assert c["finish_reason"] == "stop", f"finish_reason inatteso: {c['finish_reason']}"
assert "tool_calls" not in msg, f"Emessa tool_call nonostante tool_choice=none: {msg}"
assert (msg.get("content") or "").strip() != ""
print(f"[OK] 6d tool_choice=none OK | text={msg['content']!r}")
PY

echo
ok "TUTTI I TEST COMPLETATI CON SUCCESSO!"
