# Drivers-Ace-5 — Source Code

Source code for the ported **OnePlus Ace 5 / 13R (`giulia`, SM8650)** Windows 11 ARM64 drivers.

Precompiled binaries are in the [`main`](../../tree/main) branch.

## Directories

- `drivers/tb710gpu/` — Adreno 750 KMD (DPU10 zero-copy scanout, BOE `aa577` OLED brightness, smooth rotation)
- `drivers/ace5_adsp/` — ADSP PIL loader (`ace5adsp.sys 1.0.0.3`)
- `drivers/tb710wcn/` — WCN7850 Wi-Fi 7 bridge driver
- `drivers/tb710bt/` — WCN7850 Bluetooth transport driver (`1.0.0.13`)
- `drivers/tb710keys/` — Physical buttons (Power, VolUp, VolDn)
- `drivers/tb710batt/` — Battery & ADSP GLINK/GPRv2 driver
- `drivers/tb710pep/` — Power Engine Plug-in

> `tb710audio` is excluded until speaker volume control and distortion fixes are complete.

## Credits
- Thanks to [x9hw32](https://github.com/x9hw32) for the Wi-Fi driver for OnePlus Ace 2 Pro (`rajok`).
- Thanks to [deinthoedoka](https://github.com/deinthoedoka/TB710FU-WOA) (`DrrrrrrZM`) for the Lenovo TB710FU-WOA SM8650 drivers.
