# qairt/

## Cosa si fa qui
Ospita localmente il **Qualcomm AI Runtime SDK (QAIRT) `2.50.0.260828`**, necessario per gli header C di Genie (`GenieDialog.h`, ecc.), le librerie runtime ARM64/Hexagon V75 e i sorgenti di riferimento `examples/Genie/Genie/src/`. Non viene caricato su GitHub per limiti di dimensione e licenza Qualcomm.

## Cosa va messo qui
La cartella estratta `2.50.0.260828/` ottenuta da Qualcomm Software Center / QPM3 (`v2.50.0.260828.zip`).

## Setup automatico
Eseguire dalla root del repo:
`./scripts/setup_env.sh --qairt-zip /percorso/v2.50.0.260828.zip`
