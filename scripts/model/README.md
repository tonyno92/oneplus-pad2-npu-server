# scripts/model/

## Cosa si fa qui
Contiene gli script Python usati su host/container x86_64 nella fase di ingegnerizzazione modello (Modulo 1) per interagire con **Qualcomm AI Hub**.

## Cosa contiene
- `link_and_download.py`: invia i `LinkJob` per fondere i 10 grafi statici (`ar128`/`ar1` su `cl512..cl4096`) di ciascuno dei 4 shard e scarica i `.bin` per target `SM8650 / Hexagon V75`.
