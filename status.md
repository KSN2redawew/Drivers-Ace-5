# Main Status

- Device: OnePlus Ace 5 (`giulia` / PKG110)
- SoC: Qualcomm Snapdragon 8 Gen 3 (SM8650)
- CPU: Octa-core (1x Cortex-X4 + 5x Cortex-A720 + 2x Cortex-A520)
- GPU: Qualcomm Adreno 750
- RAM: 12GB
- Storage: 256GB UFS 4.0
- Display: 6.78" AMOLED (1264 × 2780), 120Hz
- Battery: 6415mAh

> [!IMPORTANT]
> Windows 11 ARM64 boots to Desktop with working display, brightness, rotation, touch, GPU, buttons, Wi-Fi 7, Bluetooth audio, ADSP, and battery. Speaker audio (`SIA9177`) outputs sound but needs volume control and distortion fixes.

| Feature | Notes | Status |
|---|---|---|
| UEFI | `Mu-giulia-0-xigua-gpu.img` | ✅ |
| Windows Boot | Boots to Desktop | ✅ |
| Internal Storage | UFS 4.0 | ✅ |
| microSD | Not present | ❌ |
| Display | 1264 × 2780 | ✅ |
| Touchscreen | Multi-touch | ✅ |
| GPU | Adreno 750 | ✅ |
| Side Buttons | Power, Vol Up / Down | ✅ |
| Battery | 6415mAh | ✅ |
| Charging | Basic USB detection | ⚠️ |
| USB | Type-C (Code 43 issues) | ⚠️ |
| USB OTG | USB Host | ❌ |
| Wi-Fi | Wi-Fi 7 | ✅ |
| Bluetooth | A2DP audio works | ✅ |
| Cellular Modem | 4G / 5G | ❌ |
| SIM Detection | Dual Nano-SIM | ❌ |
| Cellular Calls | Voice calls | ❌ |
| Cellular Data | Mobile internet | ❌ |
| SMS | Text messaging | ❌ |
| GPS | Navigation | ❌ |
| NFC | NFC | ❌ |
| Audio | 2× `SIA9177` (distorted, no volume) | ⚠️ |
| Microphone | Active in logs, untested | ⚠️ |
| 3.5mm Audio Jack | Not present | ❌ |
| Vibration Motor | Vibration | ❌ |
| Rear Camera | 50MP + aux | ❌ |
| Front Camera | 16MP | ❌ |
| Camera Flash | LED | ❌ |
| Fingerprint Scanner | Under-display | ❌ |

# Detailed Status

## Display

| Feature | Notes | Status |
|---|---|---|
| Display Output | 1264 × 2780 | ✅ |
| Refresh Rate | 120Hz | ✅ |
| Brightness Control | OLED backlight | ✅ |
| Touchscreen | Touch input | ✅ |
| Multi-touch | Multi-touch | ✅ |

## GPU

| Feature | Notes | Status |
|---|---|---|
| GPU Detection | Adreno 750 | ✅ |
| GPU Acceleration | Smooth in browser | ✅ |
| Display Acceleration | Zero-copy scanout | ✅ |
| DirectX | D3D11 (VRAM / 0% in Task Manager) | ⚠️ |

## Sensors

| Feature | Notes | Status |
|---|---|---|
| Accelerometer | Motion | ❌ |
| Gyroscope | Orientation | ❌ |
| Magnetometer | Magnetic field | ❌ |
| Compass | Compass | ❌ |
| Light Sensor | Ambient light | ❌ |
| Proximity Sensor | Proximity | ❌ |

## Connectivity

| Feature | Notes | Status |
|---|---|---|
| Wi-Fi | Wi-Fi 7 | ✅ |
| Bluetooth | A2DP audio works | ✅ |
| GPS | Location | ❌ |
| NFC | NFC | ❌ |
| Cellular Modem | 5G modem | ❌ |
| Dual SIM | Dual Nano-SIM | ❌ |
| SIM Detection | SIM | ❌ |
| Cellular Data | 4G / 5G | ❌ |
| Cellular Calls | Voice | ❌ |
| SMS | Messaging | ❌ |

## USB

| Feature | Notes | Status |
|---|---|---|
| USB Type-C | Code 43 on root hub | ⚠️ |
| USB Charging | Detected | ✅ |
| USB Data Transfer | Data | ❌ |
| USB Host | OTG | ❌ |

## Audio

| Feature | Notes | Status |
|---|---|---|
| Bottom Speaker | `SIA9177` (distorted, no volume) | ⚠️ |
| Top Speaker | `SIA9177` (distorted, no volume) | ⚠️ |
| Internal Microphone | Logs OK, untested | ⚠️ |
| 3.5mm Audio Jack | Not present | ❌ |
| Audio Output | BT works; speakers need tuning | ⚠️ |

## Storage

| Feature | Notes | Status |
|---|---|---|
| UFS Storage | 256GB UFS 4.0 | ✅ |
| microSD | Not present | ❌ |
| Storage Detection | Boots from UFS | ✅ |

## Power

| Feature | Notes | Status |
|---|---|---|
| Battery Detection | 6415mAh | ✅ |
| Battery Percentage | SOC / temp / voltage | ✅ |
| Charging Detection | USB Type-C | ✅ |
| Fast Charging | SuperVOOC | ❌ |
| Vibration Motor | Vibration | ❌ |

## Cameras

| Feature | Notes | Status |
|---|---|---|
| Main Camera | 50MP | ❌ |
| Secondary Cameras | Aux | ❌ |
| Front Camera | 16MP | ❌ |
| Camera Flash | LED | ❌ |
| Camera Interface | Camera driver | ❌ |

## Windows Boot Progress

| Milestone | Status |
|---|---|
| UEFI Initialization | ✅ |
| Windows Boot Manager | ✅ |
| Windows Kernel | ✅ |
| Windows System Initialization | ✅ |
| Device Driver Initialization | ✅ |
| Windows Login Screen | ✅ |
| OOBE | ✅ |

---

## Status Legend

- ✅ Working
- ⚠️ Partially working
- ❌ Not working / Not present / Not confirmed
