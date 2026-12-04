# PEUSSOK (프쏙)

[한국어](README.md)

Shows a capture card's picture on Windows with frame generation: 30 → 60, 60 → 120, and 3x/4x with some models.
No other program is needed. Without a card it also works on a remote play window (PXPlay, PS Remote Play) or a PC game.

## Download

From [Releases](https://github.com/RXTIGA90/peussok/releases/latest):

- **Peussok-Setup-x.x.x.exe**: installer
- **Peussok-x.x.x-Portable.zip**: portable (unzip and run Peussok.exe)

The files are not signed, so Windows may warn the first time: "More info → Run anyway".

## What it does

- Opens the capture card itself (DirectShow) and shows it full screen with as little delay as possible. Cards of other makers work too: NV12, P010, YUY2, UYVY (HDYC), RGB32, RGB24, I420, YV12, MJPEG.
- **Window and monitor capture**: like OBS, choose Window or Monitor as the input type. A window is taken by itself, also when other windows cover it.
- Six models: NVIDIA VFG, NVIDIA DLSS FG, AMD FSR FG, FSR 3, RIFE 4.6, RIFE 4.15 lite (and a trial extrapolation).
- **DLSS FG + VFG**: with DLSS FG, fast scenes (a quick camera turn, a person moving a lot) are made by NVIDIA VFG, which smears less there.
  - On a slower card (e.g. RTX 3070), when the game runs above 40 fps or DLSS 5 is on, only DLSS FG is used (there is no room to run both engines).
- **RTX 30**: NVIDIA VFG, NVIDIA DLSS FG and DLSS 5 also work on RTX 30 cards such as the RTX 3070.
- **DLSS 5** (NVIDIA neural rendering): a more lifelike picture. Strength 1-5, smoother skin, flicker reduction.
- **Frame rhythm**: *Even* (default) shows every picture for the same time, so G-SYNC does not flicker; *Latency first* is quicker.
- *Start early*: the model starts before the last lines of a picture are there.
- Protects HUD and text, detects scene cuts, sharpens, shows HDR on an HDR monitor, works with G-SYNC / FreeSync.
- **Recording**: what you see, made frames included, with the card's sound, to MP4 (HEVC or H.264, Ctrl+Alt+R).
- A benchmark suggests a model and settings for your computer. A model that stops or makes broken pictures is restarted, or the next one is used.
- Korean and English.

## Delay

**Arrival → screen**: from the moment a whole original has arrived from the card to the moment that original is handed to the screen.
It does not include the console, the card or the monitor.

Measured on an RTX 5080, 4K, a 30 fps game (PS5 GTA 6 recording played back), frame rhythm *Even* (default), display sync *Auto*, in ms.

| Model | Instant | Fast | Balanced | Quality |
|---|---|---|---|---|
| NVIDIA VFG 2x | 17 | 18 | 21 | 21 |
| NVIDIA VFG 3x | 24 | 25 | 28 | 28 |
| NVIDIA VFG 4x | 28 | 28 | 31 | 31 |
| NVIDIA DLSS FG 2x | 19 | 22 | 23 | 24 |
| NVIDIA DLSS FG 3x | 27 | 28 | 30 | 31 |
| NVIDIA DLSS FG 4x | 35 | 35 | 35 | 36 |
| RIFE 4.6 2x | 17 | 20 | 21 | 21 |
| RIFE 4.15 lite 2x | 18 | 20 | 22 | 22 |
| FSR 3 2x | 15 | 18 | 20 | 24 |
| AMD FSR FG 2x | 16 | 18 | 20 | 25 |

- DLSS 5 on top adds about 3-7 ms.
- The DLSS FG values include the fast scenes that VFG makes.
- The big "latency" number in the program is the time to make one picture, as other frame generation programs show it; this table is the "arrival → screen" value below it.

### Where the delay comes from

From the moment original B arrives until it is on screen (30 fps game, originals 33.3 ms apart):

| Step | What happens | Time |
|---|---|---|
| Copy | the picture goes to the graphics card | about 0.04 ms |
| Generate | the picture between A and B is made | VFG 3.2 · DLSS FG 6.2 · RIFE 4.5 · FSR 3 2.7 ms (2x) |
| HUD / text | text over the game is kept sharp | 0.2-0.6 ms |
| **Made pictures shown** | B waits while the made pictures are on screen | **2x 16.7 · 3x 22.2 · 4x 25 ms** |
| Present | handed to the screen at its refresh | 0-1.4 ms |

**Most of it is the time the made pictures are shown.** A picture between A and B needs both, and for even motion it has to go out
before B. So B goes out (multiplier − 1) / multiplier of an interval later. This is the same for every model that fills in between.
A 60 fps game has half the interval, so half this time.

*Start early* begins when about 93% of the original is there and hides part of the generating time.
The presets (Instant ... Quality) mostly change how early it starts.

#### Measured, step by step (ms)

"First made out" is the time from the arrival of the whole original to the first made picture on screen: generating and HUD work
are in it, minus what starting early overlaps (below zero: out before the original had fully arrived).

| Model / preset | Generate | First made out | Made shown | Rest | Arrival → screen |
|---|---|---|---|---|---|
| VFG 2x Instant | 3.2 | −1.5 | 16.7 | 1.4 | **16.6** |
| VFG 2x Fast | 3.2 | 1.4 | 16.7 | 0.1 | **18.2** |
| VFG 2x Balanced | 3.2 | 3.7 | 16.7 | 0.3 | **20.7** |
| VFG 2x Quality | 3.1 | 3.6 | 16.7 | 0.7 | **21.0** |
| VFG 4x Fast | 15.2* | 1.8 | 8.3 × 3 = 25 | 1.0 | **27.8** |
| VFG 4x Quality | 10.1* | 5.3 | 25 | 0.5 | **30.8** |
| DLSS FG 2x Fast | 6.2 | 4.1 | 16.7 | 0.6 | **21.4** |
| DLSS FG 2x Fast + DLSS 5 | 9.1 | 7.8 | 16.7 | 0.7 | **25.2** |
| DLSS FG 3x Fast | 14.0* | 5.1 | 11.1 × 2 = 22.2 | 0.3 | **27.6** |
| DLSS FG 4x Fast | 15.6* | 4.4 | 25 | 0 | **29.4** |
| RIFE 4.6 2x Fast | 4.5 | 2.4 | 16.7 | 0.5 | **19.6** |
| FSR 3 2x Instant | 1.7 | −2.9 | 16.7 | 1.4 | **15.2** |

\* 3x/4x: all pictures of a pair. After the first is out, the others are made while it is shown, so most of this is hidden.
Starting early overlaps the flips of the pictures before, so this time is longer, but the first picture is out 3.4 ms sooner and arrival → screen is 3 ms shorter.

- The multiplier changes the delay most (2x → 4x: about +9 ms).
- At 2x the models differ by their generating time (FSR 3 shortest, DLSS FG longest).
- *Latency first* shows the made pictures briefly right before the original: shorter (4x: 26 → 20 ms), but G-SYNC may flicker.
- Where a game often misses frames, the program waits one frame more there so it does not stutter (about +10 ms until 4 s after the last miss).

## Needs

- Windows 10/11 64 bit, a capture card (not needed for window or monitor capture).
- A graphics card with DirectX 11 and Vulkan 1.2 (FSR 3: 1.3).
- NVIDIA VFG, DLSS FG and DLSS 5: RTX 30 or newer (RTX 30 tested on an RTX 3070).
- Tested: RTX 5080 with AVerMedia GC573 (4K), RTX 3070 (1080p, 144 Hz), a USB 2.0 card (MS2109, 1080p at 30 fps over MJPEG). Reports from other cards are welcome.

## DLSS 5

The DLSS 5 file (nvngx_dlssnr.dll) comes with PEUSSOK; nothing else is needed. PEUSSOK uses only this file and does not look in game or driver folders.

## Known limits

- No streaming. The console's HDR brightness is not taken in as it is (the GC573 hands over an SDR picture). HDCP pictures cannot be shown.
- Full screen is faster than a window (a window adds 7-11 ms).
- During monitor capture, PEUSSOK full screen on that same monitor is hidden from other capture programs (OBS, remote desktop), so it does not capture itself.
- Remote play pictures are compressed and arrive unevenly, so results are a little below a capture card.
- In a quick camera turn, the edge of the screen (what comes in from outside) cannot be made exactly.
- RTX 3070, 60 fps game, DLSS 5 and frame generation together: too much for the card; generation stops and the 60 fps originals with DLSS 5 are shown evenly. At 30 fps both work.

## Privacy

The program sends nothing. The NVIDIA VFG files come with it; they are downloaded (pypi.nvidia.com) only when you press "Download again" after they were damaged.

## Build

Windows, Git Bash, PowerShell:

```
powershell -ExecutionPolicy Bypass -File engine-src/tools/Get-Toolchain.ps1
powershell -ExecutionPolicy Bypass -File engine-src/engine/Build-Engine.ps1
bash build.sh
```

For the installer, portable and source zip: `Build-Release.ps1 -Runtime <a PEUSSOK folder with the runtime files> -Out <folder>`.
The bridges for DLSS FG and AMD FSR FG need the SDKs of NVIDIA and AMD (`PK_DLSSG_SRC`, `PK_AMDFG_SRC`); without them these two models are left out.

## License

[GPL-3.0](LICENSE) with an [exception](LICENSE-EXCEPTION.txt) for the libraries of NVIDIA and AMD. Parts made by others:
[engine/THIRD_PARTY_NOTICES.txt](engine/THIRD_PARTY_NOTICES.txt) and the licenses folder. The name and the icon are not part of it.
NVIDIA, GeForce, DLSS and G-SYNC are trademarks of NVIDIA Corporation; AMD and FidelityFX are trademarks of AMD.
A personal project, not related to or endorsed by NVIDIA, AMD or any capture card maker.

Code from others is not taken in for now; bug reports and test results are very welcome (Issues).
