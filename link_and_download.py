import os
import re
from collections import defaultdict
import qai_hub as hub

OUT_DIR = "./genie_bundle_qwen3"
os.makedirs(OUT_DIR, exist_ok=True)

device = hub.Device("Samsung Galaxy S24 (Family)")

# 1. Raccoglie i 40 CompileJob riusciti di questa run
parts = defaultdict(list)
for j in hub.get_job_summaries(limit=40):
    if "qwen3_4b_instruct_2507" in j.name and "SUCCESS" in str(j.status).upper():
        m = re.search(r"(part\d+_of_\d+)", j.name)
        if m:
            parts[m.group(1)].append(j.job_id)

print("Trovati:", {k: len(v) for k, v in sorted(parts.items())})
for k, v in parts.items():
    assert len(v) == 10, f"Attesi 10 job per {k}, trovati {len(v)}!"

# 2. Ispeziona metadati (versione QAIRT/QNN) sul primo target model
sample_tm = hub.get_job(parts["part1_of_4"][0]).get_target_model()
print("Metadati target model (annotare SDK/QAIRT!):", getattr(sample_tm, "metadata", {}))

# 3. Lancia i 4 LinkJob (1 per shard)
link_jobs = {}
for part_name in sorted(parts.keys()):
    models = [hub.get_job(jid).get_target_model() for jid in parts[part_name]]
    lj = hub.submit_link_job(
        models=models,
        device=device,
        name=f"qwen3_4b_instruct_2507_{part_name}",
    )
    link_jobs[part_name] = lj
    print(f"Inviato LinkJob {part_name}: {lj.job_id} -> {lj.url}")

# 4. Attende il completamento e scarica i 4 .bin
for part_name, lj in link_jobs.items():
    print(f"Attendo {part_name} ({lj.job_id})...")
    status = lj.wait()
    print(f"Stato {part_name}: {status}")
    out_path = os.path.join(OUT_DIR, f"qwen3_4b_instruct_2507_{part_name}.bin")
    lj.download_target_model(out_path)
    print(f"Scaricato: {out_path}")

# 5. Scarica tokenizer.json e config.json del modello originale
from transformers import AutoTokenizer
tok = AutoTokenizer.from_pretrained("Qwen/Qwen3-4B-Instruct-2507")
tok.save_pretrained(OUT_DIR)
print("Fatto! Contenuto di", OUT_DIR, ":", os.listdir(OUT_DIR))
