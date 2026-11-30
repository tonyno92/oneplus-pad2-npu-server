# GitHub Copilot / VS Code Agent Instructions

Segui sempre `AGENTS.md` alla root del repository e tutte le regole in `.agents/rules/*.md`.
- Vincolo rigido: inferenza **NPU-only** su Qualcomm Hexagon V75 (`QnnHtp` + `libGenie.so`), niente CPU/GPU/`llama.cpp`/APK.
- Usa `./scripts/check_deploy.sh`, `./scripts/build.sh`, `./scripts/build_deploy.sh -y --restart` e `./scripts/test_api.sh`.
- Verifica le API Genie C 1.20.0 direttamente dentro `qairt/2.50.0.260828/` usando la skill `.agents/skills/inspect-qairt-sdk/SKILL.md`.
